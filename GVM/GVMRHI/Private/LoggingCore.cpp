#include "LoggingCore.hpp"
#include <GVMRHI/GVMAssert.hpp>

#if GVM_LOGGING_ENABLED
#include <chrono>
#include <thread>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif
#endif

namespace GVM::RHI::Internal
{
    namespace
    {
        CpuProbeConfig disabledCpuProbeConfig()
        {
            return {.enabled = False, .level = LogLevel::Off, .flushLevel = LogLevel::Off,
                .scopeEmitMode = CpuProbeScopeEmitMode::EndOnly, .emitInstant = True, .emitValue = True};
        }

        LoggingConfig disabledLoggingConfig()
        {
            return {.enabled = False, .level = LogLevel::Off, .flushLevel = LogLevel::Off,
                .mode = LoggerMode::DefaultProvider, .cpuProbe = disabledCpuProbeConfig()};
        }

        bool isChannelRequested(const LoggingConfig &c, LogChannel ch)
        {
            return c.enabled != False && (ch == LogChannel::CpuProbe
                ? (c.cpuProbe.enabled != False && c.cpuProbe.level != LogLevel::Off)
                : c.level != LogLevel::Off);
        }

        bool hasAnyLoggingRequested(const LoggingConfig &c)
        {
            return isChannelRequested(c, LogChannel::General) || isChannelRequested(c, LogChannel::CpuProbe);
        }

#if GVM_LOGGING_ENABLED
        class CallbackLoggerSink final : public ILogSink
        {
        public:
            explicit CallbackLoggerSink(const CallbackLoggerConfig &config) : mConfig(config) {}
            void log(const LogRecord &record) override
            {
                if (mConfig.callback != nullptr)
                {
                    mConfig.callback(record, mConfig.userData);
                }
            }
            void flush() override {}

        private:
            CallbackLoggerConfig mConfig = {};
        };

        LogLevel normalizeFlushLevel(LogLevel level, LogLevel flushLevel)
        {
            return (level != LogLevel::Off && flushLevel != LogLevel::Off && static_cast<uint32_t>(flushLevel) < static_cast<uint32_t>(level))
                ? level : flushLevel;
        }

        LoggingConfig normalizeLoggingConfig(const LoggingConfig &config)
        {
            if (config.enabled == False)
            {
                return disabledLoggingConfig();
            }
            LoggingConfig normalized = config;
            normalized.flushLevel = normalizeFlushLevel(normalized.level, normalized.flushLevel);
            if (normalized.cpuProbe.enabled == False || normalized.cpuProbe.level == LogLevel::Off)
            {
                normalized.cpuProbe = disabledCpuProbeConfig();
            }
            else
            {
                normalized.cpuProbe.flushLevel = normalizeFlushLevel(normalized.cpuProbe.level, normalized.cpuProbe.flushLevel);
            }
            return hasAnyLoggingRequested(normalized) ? normalized : disabledLoggingConfig();
        }

        LogLevel mostVerboseEnabledLevel(LogLevel current, LogLevel candidate)
        {
            if (candidate == LogLevel::Off)
            {
                return current;
            }
            return (current == LogLevel::Off || static_cast<uint32_t>(candidate) < static_cast<uint32_t>(current)) ? candidate : current;
        }

        /** Computes the most verbose enabled level (or flush level) across general and CPU-probe channels. */
        LogLevel effectiveProviderThreshold(const LoggingConfig &config, bool flush)
        {
            LogLevel level = LogLevel::Off;
            if (isChannelRequested(config, LogChannel::General))
            {
                level = mostVerboseEnabledLevel(level, flush ? config.flushLevel : config.level);
            }
            if (isChannelRequested(config, LogChannel::CpuProbe))
            {
                level = mostVerboseEnabledLevel(level, flush ? config.cpuProbe.flushLevel : config.cpuProbe.level);
            }
            return level;
        }

        eastl::shared_ptr<ILogSink> createLoggerForConfig(GraphicsBackend backend, const LoggingConfig &config)
        {
            if (!hasAnyLoggingRequested(config))
            {
                return {};
            }
            if (config.mode == LoggerMode::Callback)
            {
                GVM_REQUIRE(config.callback.callback != nullptr,
                    "Logging mode=Callback requires callback.callback to be non-null.");
                return eastl::make_shared<CallbackLoggerSink>(config.callback);
            }

            LoggerRegistry &registry = getLoggerRegistry();
            const eastl::string providerName = config.mode == LoggerMode::DefaultProvider
                ? registry.getDefaultFactoryName() : config.registeredProvider.providerName;
            GVM_REQUIRE(!providerName.empty(),
                config.mode == LoggerMode::DefaultProvider
                    ? "Logging was enabled, but no default logger provider is registered."
                    : "Logging mode=RegisteredProvider requires providerName to be non-empty.");
            const eastl::shared_ptr<ILoggerFactory> factory = registry.findFactory(providerName);
            GVM_REQUIRE(factory != nullptr, "The requested logger provider is not registered.");
            LoggerCreateInfo createInfo = {backend, config, effectiveProviderThreshold(config, false), effectiveProviderThreshold(config, true)};
            const eastl::vector<LoggerOption> &options =
                config.mode == LoggerMode::RegisteredProvider ? config.registeredProvider.options : eastl::vector<LoggerOption>{};
            return factory->create(createInfo, options);
        }
#endif
    } // namespace

    ILogSink::~ILogSink() = default;
    ILoggerFactory::~ILoggerFactory() = default;
    LoggerRegistry::LoggerRegistry() = default;
    LoggerRegistry::~LoggerRegistry() = default;
    LogContext::LogContext(GraphicsBackend backend) : mBackend(backend), mConfig(disabledLoggingConfig()) {}
    LogContext::~LogContext() = default;
    void LogContext::emit(LogLevel level, eastl::string_view category, const eastl::string &message) { emit(LogChannel::General, level, category, message); }
    bool LogContext::shouldLog(LogLevel level) const { return shouldLog(LogChannel::General, level); }
    GraphicsBackend LogContext::getBackend() const { return mBackend; }

    LoggingConfig LogContext::getConfig() const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mConfig;
    }

#if GVM_LOGGING_ENABLED
    void LoggerRegistry::registerFactory(const eastl::shared_ptr<ILoggerFactory> &factory)
    {
        if (!factory)
        {
            return;
        }
        const eastl::string_view name = factory->getName();
        GVM_REQUIRE(!name.empty(), "Logger factory name cannot be empty.");
        std::lock_guard<std::mutex> lock(mMutex);
        mFactories[eastl::string(name)] = factory;
    }

    void LoggerRegistry::unregisterFactory(eastl::string_view name)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mFactories.erase(eastl::string(name));
        if (mDefaultFactoryName == name)
        {
            mDefaultFactoryName.clear();
        }
    }

    eastl::shared_ptr<ILoggerFactory> LoggerRegistry::findFactory(eastl::string_view name) const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        const auto it = mFactories.find(eastl::string(name));
        return it != mFactories.end() ? it->second : eastl::shared_ptr<ILoggerFactory>{};
    }

    void LoggerRegistry::setDefaultFactory(eastl::string_view name)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        GVM_REQUIRE(name.empty() || mFactories.find(eastl::string(name)) != mFactories.end(),
            "Cannot set the default logger provider to an unregistered factory.");
        mDefaultFactoryName = eastl::string(name);
    }

    eastl::string LoggerRegistry::getDefaultFactoryName() const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        return mDefaultFactoryName;
    }

    void LogContext::configure(const LoggingConfig &config)
    {
        const LoggingConfig normalized = normalizeLoggingConfig(config);
        eastl::shared_ptr<ILogSink> nextLogger = normalized.enabled != False ? createLoggerForConfig(mBackend, normalized) : eastl::shared_ptr<ILogSink>{};
        eastl::shared_ptr<ILogSink> previousLogger;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            previousLogger = mActiveLogger;
            mConfig = normalized;
            mActiveLogger = nextLogger;
        }
        if (previousLogger)
        {
            previousLogger->flush();
        }
    }

    void LogContext::emit(LogChannel channel, LogLevel level, eastl::string_view category, const eastl::string &message)
    {
        eastl::shared_ptr<ILogSink> logger;
        LogLevel flushLevel = LogLevel::Off;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            const LogLevel threshold = channel == LogChannel::CpuProbe ? mConfig.cpuProbe.level : mConfig.level;
            if (mConfig.enabled == False || !isChannelRequested(mConfig, channel) || !isLogLevelEnabled(level, threshold))
            {
                return;
            }
            logger = mActiveLogger;
            flushLevel = channel == LogChannel::CpuProbe ? mConfig.cpuProbe.flushLevel : mConfig.flushLevel;
        }
        if (!logger)
        {
            return;
        }

        LogRecord record = {};
        record.backend = mBackend;
        record.level = level;
        record.channel = channel;
        record.category.assign(category.data(), category.size());
        record.message = message;
        record.timestampNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
        record.threadId = static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
#if defined(_WIN32)
        record.processId = static_cast<uint32_t>(_getpid());
#else
        record.processId = static_cast<uint32_t>(getpid());
#endif
        logger->log(record);
        if (isLogLevelEnabled(level, flushLevel))
        {
            logger->flush();
        }
    }

    void LogContext::flush()
    {
        eastl::shared_ptr<ILogSink> logger;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            logger = mActiveLogger;
        }
        if (logger)
        {
            logger->flush();
        }
    }

    bool LogContext::shouldLog(LogChannel channel, LogLevel level) const
    {
        std::lock_guard<std::mutex> lock(mMutex);
        const LogLevel threshold = channel == LogChannel::CpuProbe ? mConfig.cpuProbe.level : mConfig.level;
        return mConfig.enabled != False && static_cast<bool>(mActiveLogger) &&
               isChannelRequested(mConfig, channel) && isLogLevelEnabled(level, threshold);
    }

    bool isLogLevelEnabled(LogLevel requestedLevel, LogLevel threshold)
    {
        return threshold != LogLevel::Off &&
               requestedLevel != LogLevel::Off &&
               static_cast<uint32_t>(requestedLevel) >= static_cast<uint32_t>(threshold);
    }

    LoggerRegistry &getLoggerRegistry()
    {
        static LoggerRegistry registry;
        static const bool initialized = []()
        {
            registerBuiltInLoggerProviders(registry);
            return true;
        }();
        (void)initialized;
        return registry;
    }
#else
    void LoggerRegistry::registerFactory(const eastl::shared_ptr<ILoggerFactory> &) {}
    void LoggerRegistry::unregisterFactory(eastl::string_view) {}
    eastl::shared_ptr<ILoggerFactory> LoggerRegistry::findFactory(eastl::string_view) const { return {}; }
    void LoggerRegistry::setDefaultFactory(eastl::string_view) {}
    eastl::string LoggerRegistry::getDefaultFactoryName() const { return {}; }

    void LogContext::configure(const LoggingConfig &config)
    {
        GVM_REQUIRE(!hasAnyLoggingRequested(config),
            "Logging was requested, but this build was compiled with GVM_LOGGING_ENABLED=0.");
        std::lock_guard<std::mutex> lock(mMutex);
        mConfig = disabledLoggingConfig();
        mActiveLogger.reset();
    }

    void LogContext::emit(LogChannel, LogLevel, eastl::string_view, const eastl::string &) {}
    void LogContext::flush() {}
    bool LogContext::shouldLog(LogChannel, LogLevel) const { return false; }
    bool isLogLevelEnabled(LogLevel, LogLevel) { return false; }

    LoggerRegistry &getLoggerRegistry()
    {
        static LoggerRegistry registry;
        return registry;
    }
#endif

    namespace
    {
        /** Adapts an internal LogContext to the public LoggerImpl handle interface. */
        class PublicLoggerAdapter final : public LoggerImpl
        {
        public:
            explicit PublicLoggerAdapter(eastl::shared_ptr<LogContext> logContext) : mLogContext(eastl::move(logContext)) {}
            GraphicsBackend getBackend() const override { return mLogContext ? mLogContext->getBackend() : GraphicsBackend::Undefined; }
            LoggingConfig getConfig() const override { return mLogContext ? mLogContext->getConfig() : LoggingConfig{}; }
            bool shouldLogChannel(LogChannel channel, LogLevel level) const override { return mLogContext && mLogContext->shouldLog(channel, level); }
            void flush() override
            {
                if (mLogContext)
                {
                    mLogContext->flush();
                }
            }
            void logChannel(LogChannel channel, LogLevel level, eastl::string_view category, eastl::string_view message) override
            {
                if (mLogContext)
                {
                    mLogContext->emit(channel, level, category, eastl::string(message.data(), message.size()));
                }
            }

        private:
            eastl::shared_ptr<LogContext> mLogContext;
        };
    } // namespace

    Logger createPublicLogger(const eastl::shared_ptr<LogContext> &logContext)
    {
        return logContext ? Logger(new PublicLoggerAdapter(logContext)) : Logger{};
    }
} // namespace GVM::RHI::Internal
