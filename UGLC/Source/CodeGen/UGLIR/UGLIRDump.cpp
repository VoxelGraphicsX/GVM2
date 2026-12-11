#include <CodeGen/UGLIR/UGLIRDump.hpp>
#include <CodeGen/UGLIR/UGLIRTypeUtils.hpp>

#include <array>
#include <sstream>
#include <utility>

namespace UGLC::CodeGen::UGLIR
{
    namespace
    {
        /** Returns the table entry indexed by an enum value, or "unknown" when out of range. */
        template <typename EnumT, size_t N>
        const char *enumName(EnumT value, const std::array<const char *, N> &names)
        {
            const size_t index = static_cast<size_t>(value);
            return index < N ? names[index] : "unknown";
        }

        const char *toString(ShaderStage stage)
        {
            static constexpr std::array<const char *, 4> kNames = {"none", "vertex", "fragment", "compute"};
            return enumName(stage, kNames);
        }

        const char *toString(ShaderEntryKind entryKind)
        {
            static constexpr std::array<const char *, 5> kNames = {"none", "compute", "vertex", "fragment", "pixel_local"};
            return enumName(entryKind, kNames);
        }

        const char *toString(TypeKind kind)
        {
            static constexpr std::array<const char *, 16> kNames = {
                "void", "bool", "int", "uint", "float", "half", "vector", "matrix",
                "array", "struct", "resource", "sampler", "texture", "buffer", "workgroup", "reference_alias",
            };
            return enumName(kind, kNames);
        }

        const char *toString(TypeRole role)
        {
            static constexpr std::array<const char *, 3> kNames = {"value", "implementation_only", "swizzle_proxy"};
            return enumName(role, kNames);
        }

        const char *toString(ExpressionKind kind)
        {
            static constexpr std::array<const char *, 12> kNames = {
                "literal", "decl_ref", "this_ref", "member_ref", "subscript", "call",
                "construct", "cast", "binary", "unary", "conditional", "store",
            };
            return enumName(kind, kNames);
        }

        const char *toString(IntrinsicCallKind kind)
        {
            static constexpr std::array<const char *, 90> kNames = {
                "none",
                "discard_fragment",
                "clip",
                "group_memory_barrier",
                "group_memory_barrier_with_group_sync",
                "device_memory_barrier",
                "device_memory_barrier_with_group_sync",
                "all_memory_barrier",
                "all_memory_barrier_with_group_sync",
                "atomic_add",
                "atomic_and",
                "atomic_or",
                "atomic_min",
                "atomic_max",
                "atomic_load",
                "atomic_store",
                "atomic_compare_exchange",
                "wave_get_lane_index",
                "wave_get_lane_count",
                "wave_active_ballot",
                "wave_active_count_bits",
                "wave_prefix_count_bits",
                "wave_prefix_sum",
                "wave_read_lane_at",
                "wave_read_lane_first",
                "wave_match",
                "quad_read_lane_at",
                "quad_read_across_x",
                "quad_read_across_y",
                "quad_read_across_diagonal",
                "bitcast_asfloat",
                "bitcast_asuint",
                "bitcast_asint",
                "math_abs",
                "math_acos",
                "math_all",
                "math_any",
                "math_asin",
                "math_atan",
                "math_atan2",
                "math_ceil",
                "math_clamp",
                "math_cos",
                "math_cross",
                "math_ddx",
                "math_ddy",
                "math_distance",
                "math_dot",
                "math_exp",
                "math_exp2",
                "math_floor",
                "math_frac",
                "math_fmod",
                "math_firstbit_high",
                "math_firstbit_low",
                "math_length",
                "math_lerp",
                "math_log",
                "math_log2",
                "math_max",
                "math_min",
                "math_modf",
                "math_mul",
                "math_normalize",
                "math_pow",
                "math_reflect",
                "math_round",
                "math_rsqrt",
                "math_saturate",
                "math_sign",
                "math_sin",
                "math_sincos",
                "math_sqrt",
                "math_step",
                "math_smoothstep",
                "math_tan",
                "math_transpose",
                "uniform_buffer_read",
                "input_attachment_read",
                "texture_read",
                "texture_write",
                "texture_sample",
                "texture_sample_level",
                "texture_sample_grad",
                "texture_gather",
                "texture_gather_red",
                "texture_gather_green",
                "texture_gather_blue",
                "texture_gather_alpha",
                "texture_get_dimensions",
            };
            static_assert(static_cast<size_t>(IntrinsicCallKind::TextureGetDimensions) + 1u == kNames.size());
            return enumName(kind, kNames);
        }

        const char *toString(ConstructKind kind)
        {
            static constexpr std::array<const char *, 5> kNames = {
                "none", "scalar_convert", "vector_splat", "vector_from_components", "aggregate",
            };
            return enumName(kind, kNames);
        }

        const char *toString(StatementKind kind)
        {
            static constexpr std::array<const char *, 11> kNames = {
                "block", "var", "return", "if", "switch", "for", "while", "do", "break", "continue", "expr",
            };
            return enumName(kind, kNames);
        }

        const char *toString(FunctionLinkage linkage)
        {
            static constexpr std::array<const char *, 2> kNames = {"internal", "exported"};
            return enumName(linkage, kNames);
        }

        const char *toString(ResourceKind kind)
        {
            static constexpr std::array<const char *, 7> kNames = {
                "unknown", "uniform_buffer", "storage_buffer", "texture", "storage_texture", "sampler", "input_attachment",
            };
            return enumName(kind, kNames);
        }

        const char *toString(AccessMode mode)
        {
            static constexpr std::array<const char *, 3> kNames = {"read", "write", "read_write"};
            return enumName(mode, kNames);
        }

        /** Appends one indentation level using two spaces per level. */
        void appendIndent(std::ostringstream &stream, int indentLevel)
        {
            for (int i = 0; i < indentLevel; ++i)
            {
                stream << "  ";
            }
        }

        /** Appends one escaped quoted string to the text dump. */
        void appendQuoted(std::ostringstream &stream, const std::string &value)
        {
            stream << '"';
            for (char ch : value)
            {
                if (ch == '\\')
                {
                    stream << "\\\\";
                }
                else if (ch == '"')
                {
                    stream << "\\\"";
                }
                else if (ch == '\n')
                {
                    stream << "\\n";
                }
                else if (ch == '\r')
                {
                    stream << "\\r";
                }
                else if (ch == '\t')
                {
                    stream << "\\t";
                }
                else
                {
                    stream << ch;
                }
            }
            stream << '"';
        }

        /** Appends a labeled quoted field to the text dump. */
        void appendQuotedField(std::ostringstream &stream, const char *label, const std::string &value)
        {
            stream << ' ' << label << ' ';
            appendQuoted(stream, value);
        }

        /** Appends a source location using the stable text dump spelling. */
        void appendSourceLocationText(std::ostringstream &stream, const SourceLocation &location)
        {
            appendQuotedField(stream, "source", location.file);
            stream << ':' << location.line << ':' << location.column;
        }

        /** Appends a shader stage visibility list using the stable text dump spelling. */
        void appendStageListText(std::ostringstream &stream, const std::vector<ShaderStage> &stages)
        {
            stream << " stages";
            if (stages.empty())
            {
                stream << " none";
                return;
            }
            for (ShaderStage stage : stages)
            {
                stream << ' ' << toString(stage);
            }
        }

        /** Appends one expression subtree to the text dump. */
        void appendExpressionText(std::ostringstream &stream, const Expression &expression, int indentLevel)
        {
            appendIndent(stream, indentLevel);
            stream << "expr " << toString(expression.kind);
            appendQuotedField(stream, "type", expression.type);
            stream << " intrinsic " << toString(expression.intrinsicCallKind)
                   << " construct_kind " << toString(expression.constructInfo.kind);
            if (expression.constructInfo.targetScalarKind != ScalarKind::None)
            {
                appendQuotedField(stream, "construct_scalar_kind", toString(expression.constructInfo.targetScalarKind));
            }
            if (expression.constructInfo.targetComponentCount != 0)
            {
                stream << " construct_components " << expression.constructInfo.targetComponentCount;
            }
            if (!expression.name.empty())
            {
                appendQuotedField(stream, "name", expression.name);
            }
            if (!expression.value.empty())
            {
                appendQuotedField(stream, "value", expression.value);
            }
            if (!expression.operatorName.empty())
            {
                appendQuotedField(stream, "op", expression.operatorName);
                if (expression.isPostfix)
                {
                    stream << " postfix";
                }
            }
            if (!expression.computationType.empty())
            {
                appendQuotedField(stream, "computation-type", expression.computationType);
            }
            appendSourceLocationText(stream, expression.sourceLocation);
            stream << '\n';

            for (const ConstructComponent &component : expression.constructInfo.components)
            {
                appendIndent(stream, indentLevel + 1);
                stream << "construct_component operand " << component.operandIndex
                       << " source_component " << component.sourceComponentIndex;
                appendQuotedField(stream, "source_scalar_kind", toString(component.sourceScalarKind));
                appendQuotedField(stream, "target_scalar_kind", toString(component.targetScalarKind));
                stream << " source_is_vector " << (component.sourceIsVector ? "true" : "false") << '\n';
            }
            for (const Expression &operand : expression.operands)
            {
                appendExpressionText(stream, operand, indentLevel + 1);
            }
        }

        /** Appends one statement subtree to the text dump. */
        void appendStatementText(std::ostringstream &stream, const Statement &statement, int indentLevel)
        {
            appendIndent(stream, indentLevel);
            stream << "stmt " << toString(statement.kind);
            if (!statement.name.empty())
            {
                appendQuotedField(stream, "name", statement.name);
            }
            if (!statement.type.empty())
            {
                appendQuotedField(stream, "type", statement.type);
            }
            appendSourceLocationText(stream, statement.sourceLocation);
            stream << '\n';

            for (const Expression &expression : statement.expressions)
            {
                appendExpressionText(stream, expression, indentLevel + 1);
            }
            for (const Statement &child : statement.children)
            {
                appendStatementText(stream, child, indentLevel + 1);
            }
            if (!statement.elseChildren.empty())
            {
                appendIndent(stream, indentLevel + 1);
                stream << "else\n";
                for (const Statement &child : statement.elseChildren)
                {
                    appendStatementText(stream, child, indentLevel + 2);
                }
            }
            for (const SwitchCase &switchCase : statement.switchCases)
            {
                appendIndent(stream, indentLevel + 1);
                stream << (switchCase.isDefault ? "default" : "case");
                appendSourceLocationText(stream, switchCase.sourceLocation);
                stream << '\n';
                for (const Expression &label : switchCase.labels)
                {
                    appendExpressionText(stream, label, indentLevel + 2);
                }
                for (const Statement &child : switchCase.body)
                {
                    appendStatementText(stream, child, indentLevel + 2);
                }
            }
        }

        /** Appends one type to the text dump. */
        void appendTypeText(std::ostringstream &stream, const Type &type)
        {
            appendIndent(stream, 2);
            stream << "type ";
            appendQuoted(stream, type.name);
            stream << " kind " << toString(type.kind) << " scalar_kind " << toString(type.scalarKind);
            if (type.bitWidth != 0)
            {
                stream << " bit_width " << type.bitWidth;
            }
            if (!type.elementType.empty())
            {
                appendQuotedField(stream, "element", type.elementType);
            }
            if (type.vectorWidth != 0)
            {
                stream << " vector_width " << type.vectorWidth;
            }
            if (type.matrixColumns != 0 || type.matrixRows != 0)
            {
                stream << " matrix " << type.matrixColumns << 'x' << type.matrixRows;
            }
            if (type.arrayCount != 0)
            {
                stream << " array_count " << type.arrayCount;
            }
            if (type.resourceKind != ResourceKind::Unknown)
            {
                stream << " resource_kind " << toString(type.resourceKind);
            }
            stream << " access " << toString(type.accessMode);
            if (type.textureDimension != TextureDimension::None)
            {
                appendQuotedField(stream, "texture_dimension", toString(type.textureDimension));
            }
            if (type.textureFormat != TextureFormat::Unknown)
            {
                appendQuotedField(stream, "texture_format", toString(type.textureFormat));
            }
            if (type.isMultisampled)
            {
                stream << " multisampled true";
            }
            if (type.role != TypeRole::Value)
            {
                stream << " role " << toString(type.role) << " implementation_only true";
            }
            appendSourceLocationText(stream, type.sourceLocation);
            stream << '\n';

            for (const TypeField &field : type.fields)
            {
                appendIndent(stream, 3);
                stream << "field ";
                appendQuoted(stream, field.name);
                appendQuotedField(stream, "type", field.type);
                appendQuotedField(stream, "semantic", semanticDisplayName(field.semanticKind, field.semanticIndex));
                stream << " location " << field.location << " offset " << field.offset;
                appendSourceLocationText(stream, field.sourceLocation);
                stream << '\n';
            }
        }

        /** Appends one function to the text dump. */
        void appendFunctionText(std::ostringstream &stream, const Function &function)
        {
            appendIndent(stream, 2);
            stream << "function ";
            appendQuoted(stream, function.name);
            stream << " linkage " << toString(function.linkage)
                   << " stage " << toString(function.stage)
                   << " entry_kind " << toString(function.entryKind)
                   << " entry " << (function.isEntryPoint ? "true" : "false");
            appendQuotedField(stream, "return", function.returnType);
            appendSourceLocationText(stream, function.sourceLocation);
            stream << '\n';

            appendIndent(stream, 3);
            stream << "workgroup_size " << function.workgroupSize[0] << ' '
                   << function.workgroupSize[1] << ' ' << function.workgroupSize[2] << '\n';
            appendIndent(stream, 3);
            stream << "params\n";
            for (const FunctionParameter &parameter : function.parameters)
            {
                appendIndent(stream, 4);
                stream << "param ";
                appendQuoted(stream, parameter.name);
                appendQuotedField(stream, "type", parameter.type);
                appendQuotedField(stream, "semantic", semanticDisplayName(parameter.semanticKind, parameter.semanticIndex));
                stream << " passing_mode " << toString(parameter.passingMode)
                       << " reference " << (parameter.isReference ? "true" : "false")
                       << " const_reference " << (parameter.isConstReference ? "true" : "false");
                appendSourceLocationText(stream, parameter.sourceLocation);
                stream << '\n';
            }
            appendIndent(stream, 3);
            stream << "body\n";
            for (const Statement &statement : function.body)
            {
                appendStatementText(stream, statement, 4);
            }
        }

        /** Appends one reflected resource binding to the text dump. */
        void appendResourceBindingText(std::ostringstream &stream, const ResourceBinding &resource)
        {
            appendIndent(stream, 3);
            stream << "resource ";
            appendQuoted(stream, resource.name);
            stream << " kind " << toString(resource.kind)
                   << " set " << resource.bindGroupIndex
                   << " binding " << resource.bindingIndex
                   << " access " << toString(resource.effectiveAccessMode());
            appendQuotedField(stream, "element", resource.elementType);
            stream << " array_count " << resource.arrayCount;
            appendQuotedField(stream, "texture_dimension", toString(resource.textureDimension));
            appendQuotedField(stream, "texture_format", toString(resource.textureFormat));
            stream << " multisampled " << (resource.isMultisampled ? "true" : "false")
                   << " input_attachment " << resource.inputAttachmentIndex;
            appendQuotedField(stream, "resource_role", toString(resource.resourceRole));
            stream << " resource_index " << resource.resourceIndex;
            appendStageListText(stream, resource.visibleStages);
            appendSourceLocationText(stream, resource.sourceLocation);
            stream << '\n';
        }

        /** Appends one stage IO binding to the text dump. */
        void appendStageIOBindingText(std::ostringstream &stream, const StageIOBinding &binding, int indentLevel)
        {
            appendIndent(stream, indentLevel);
            stream << "io ";
            appendQuoted(stream, binding.name);
            appendQuotedField(stream, "type", binding.type);
            appendQuotedField(stream, "semantic", semanticDisplayName(binding.semanticKind, binding.semanticIndex));
            stream << " location " << binding.location << " index " << binding.index;
            appendSourceLocationText(stream, binding.sourceLocation);
            stream << '\n';
        }
    } // namespace

    /** Returns a deterministic human-readable dump for a complete UGLIR module. */
    std::string dumpModuleAsText(const Module &module)
    {
        std::ostringstream stream;
        stream << "module ";
        appendQuoted(stream, module.name);
        appendSourceLocationText(stream, module.sourceLocation);
        stream << '\n';

        appendIndent(stream, 1);
        stream << "types\n";
        for (const Type &type : module.types)
        {
            appendTypeText(stream, type);
        }

        appendIndent(stream, 1);
        stream << "functions\n";
        for (const Function &function : module.functions)
        {
            appendFunctionText(stream, function);
        }

        appendIndent(stream, 1);
        stream << "reflection\n";
        appendIndent(stream, 2);
        stream << "entry ";
        appendQuoted(stream, module.reflection.entryName);
        stream << " stage " << toString(module.reflection.stage)
               << " entry_kind " << toString(module.reflection.entryKind) << '\n';
        appendIndent(stream, 2);
        stream << "workgroup_size " << module.reflection.workgroupSize[0] << ' '
               << module.reflection.workgroupSize[1] << ' ' << module.reflection.workgroupSize[2] << '\n';
        appendIndent(stream, 2);
        stream << "stage_inputs\n";
        for (const StageIOBinding &binding : module.reflection.stageInputs)
        {
            appendStageIOBindingText(stream, binding, 3);
        }
        appendIndent(stream, 2);
        stream << "stage_outputs\n";
        for (const StageIOBinding &binding : module.reflection.stageOutputs)
        {
            appendStageIOBindingText(stream, binding, 3);
        }
        appendIndent(stream, 2);
        stream << "resources\n";
        for (const ResourceBinding &resource : module.reflection.resources)
        {
            appendResourceBindingText(stream, resource);
        }
        return stream.str();
    }
} // namespace UGLC::CodeGen::UGLIR
