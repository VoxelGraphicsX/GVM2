#include "LoggingCore.hpp"
#include <GVMRHI/GVMAssert.hpp>

#include <spdlog/logger.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

namespace GVM::RHI::Internal
{
    namespace
    {
        constexpr size_t kLogFileBufferSize = 256u * 1024u;

        class DurableFileSink final : public spdlog::sinks::base_sink<std::mutex>
        {
        public:
            DurableFileSink(std::string filePath, bool append, bool forceFsync)
                : mFilePath(std::move(filePath))
                , mForceFsync(forceFsync)
                , mBuffer(kLogFileBufferSize, '\0')
            {
                mFile = std::fopen(mFilePath.c_str(), append ? "ab" : "wb");
                GVM_REQUIRE(mFile != nullptr, "Failed to open the configured log file.");
                std::setvbuf(mFile, mBuffer.data(), _IOFBF, mBuffer.size());
            }

            ~DurableFileSink() override
            {
                if (mFile != nullptr)
                {
                    flush_();
                    std::fclose(mFile);
                    mFile = nullptr;
                }
            }

        protected:
            void sink_it_(const spdlog::details::log_msg &msg) override
            {
                if (mFile == nullptr)
                {
                    return;
                }
                spdlog::memory_buf_t formatted;
                this->formatter_->format(msg, formatted);
                const size_t written = std::fwrite(formatted.data(), sizeof(char), formatted.size(), mFile);
                GVM_REQUIRE(written == formatted.size(), "Failed to write the full log message to disk.");
            }

            void flush_() override
            {
                if (mFile == nullptr)
                {
                    return;
                }
                std::fflush(mFile);
                if (mForceFsync)
                {
#if defined(_WIN32)
                    _commit(_fileno(mFile));
#else
                    fsync(fileno(mFile));
#endif
                }
            }

        private:
            std::string mFilePath;
            std::FILE *mFile = nullptr;
            bool mForceFsync = false;
            std::vector<char> mBuffer;
        };

        /** Finds a typed logger option by key, returning nullptr if absent or failing fast on type mismatch. */
        const LoggerOption *findTypedOption(const eastl::vector<LoggerOption> &options, eastl::string_view key, LoggerOptionValueType expected)
        {
            for (const LoggerOption &option : options)
            {
                if (option.key == key)
                {
                    GVM_REQUIRE(option.value.type == expected, "Logger option type mismatch.");
                    return &option;
                }
            }
            return nullptr;
        }

        bool readBoolOption(const eastl::vector<LoggerOption> &options, eastl::string_view key, bool defaultValue)
        {
            const LoggerOption *opt = findTypedOption(options, key, LoggerOptionValueType::Bool);
            return opt != nullptr ? (opt->value.boolValue != False) : defaultValue;
        }

        eastl::string readStringOption(const eastl::vector<LoggerOption> &options, eastl::string_view key, eastl::string defaultValue)
        {
            const LoggerOption *opt = findTypedOption(options, key, LoggerOptionValueType::String);
            return opt != nullptr ? opt->value.stringValue : defaultValue;
        }

        const char *toBackendName(GraphicsBackend backend)
        {
            return backend == GraphicsBackend::Vulkan ? "vulkan" : (backend == GraphicsBackend::Metal ? "metal" : "unknown");
        }

        spdlog::level::level_enum toSpdlogLevel(LogLevel level)
        {
            constexpr spdlog::level::level_enum kMap[] = {
                spdlog::level::trace, spdlog::level::debug, spdlog::level::info,
                spdlog::level::warn, spdlog::level::err, spdlog::level::off,
            };
            const uint32_t idx = static_cast<uint32_t>(level);
            return idx < 6u ? kMap[idx] : spdlog::level::off;
        }

        class SpdlogLoggerSink final : public ILogSink
        {
        public:
            explicit SpdlogLoggerSink(std::shared_ptr<spdlog::logger> logger)
                : mLogger(std::move(logger))
            {
            }

            void log(const LogRecord &record) override
            {
                const auto level = toSpdlogLevel(record.level);
                if (!mLogger || !mLogger->should_log(level))
                {
                    return;
                }
                const bool hasCat = !record.category.empty();
                if (record.channel == LogChannel::General)
                {
                    if (hasCat)
                    {
                        mLogger->log(level, "[{}] {}", record.category.c_str(), record.message.c_str());
                    }
                    else
                    {
                        mLogger->log(level, "{}", record.message.c_str());
                    }
                    return;
                }
                const char *ch = record.channel == LogChannel::CpuProbe ? "cpu-probe" : "log";
                if (hasCat)
                {
                    mLogger->log(level, "[{}] [{}] {}", ch, record.category.c_str(), record.message.c_str());
                }
                else
                {
                    mLogger->log(level, "[{}] {}", ch, record.message.c_str());
                }
            }

            void flush() override
            {
                if (mLogger)
                {
                    mLogger->flush();
                }
            }

        private:
            std::shared_ptr<spdlog::logger> mLogger;
        };

        class SpdlogLoggerFactory final : public ILoggerFactory
        {
        public:
            eastl::string_view getName() const override
            {
                return "spdlog";
            }

            eastl::shared_ptr<ILogSink> create(const LoggerCreateInfo &createInfo, const eastl::vector<LoggerOption> &options) override
            {
                const eastl::string sinks = readStringOption(options, "sinks", "console");
                std::vector<spdlog::sink_ptr> resolvedSinks;
                if (sinks.find("console") != eastl::string::npos)
                {
                    if (readBoolOption(options, "color_console", true))
                    {
                        resolvedSinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());
                    }
                    else
                    {
                        resolvedSinks.push_back(std::make_shared<spdlog::sinks::stdout_sink_mt>());
                    }
                }
                if (sinks.find("file") != eastl::string::npos)
                {
                    const eastl::string dir = readStringOption(options, "output_directory", ".");
                    const eastl::string file = readStringOption(options, "file_name", eastl::string("gvm_") + toBackendName(createInfo.backend) + "_backend.log");
                    const std::filesystem::path outputPath = std::filesystem::path(dir.c_str()) / file.c_str();
                    if (readBoolOption(options, "create_parent_directories", true) && !outputPath.parent_path().empty())
                    {
                        std::error_code ec;
                        std::filesystem::create_directories(outputPath.parent_path(), ec);
                        GVM_REQUIRE(!ec, "The spdlog logger provider failed to create log output directories.");
                    }
                    resolvedSinks.push_back(std::make_shared<DurableFileSink>(
                        outputPath.string(), readBoolOption(options, "append", true), readBoolOption(options, "force_fsync", false)));
                }
                GVM_REQUIRE(!resolvedSinks.empty(), "The spdlog logger provider requires at least one sink.");

                auto logger = std::make_shared<spdlog::logger>(
                    std::string("gvm.") + toBackendName(createInfo.backend), resolvedSinks.begin(), resolvedSinks.end());
                logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%P:%t] [%n] [%^%l%$] %v");
                logger->set_level(toSpdlogLevel(createInfo.level));
                logger->flush_on(toSpdlogLevel(createInfo.flushLevel));
                return eastl::make_shared<SpdlogLoggerSink>(eastl::move(logger));
            }
        };
    } // namespace

    void registerBuiltInLoggerProviders(LoggerRegistry &registry)
    {
        registry.registerFactory(eastl::make_shared<SpdlogLoggerFactory>());
        registry.setDefaultFactory("spdlog");
    }
} // namespace GVM::RHI::Internal
