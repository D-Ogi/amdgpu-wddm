// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// shader-container: DXBC container reconstruction from the D3D12 DDI shader payload, engine-ddi's native shader
// intake; see shader-container.h for the contract and the provenance, README.md for the deviations from the D3D11
// code.

#include "shader-container.h"
#include "dxil-metadata.h"

#include <d3dcommon.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

namespace engine_ddi::shader_container {
namespace {

using Entry = D3D12DDIARG_SIGNATURE_ENTRY_0012;

constexpr UINT Registerless = ~0u;

// Enumerators of the WDK and SDK headers as unsigned values, for comparisons without sign warnings.
template <typename T>
constexpr uint32_t U(T value)
{
    return uint32_t(value);
}

void PutTag(std::vector<uint8_t>& out, const char tag[4])
{
    for (int i = 0; i < 4; i++)
        out.push_back(uint8_t(tag[i]));
}

// Name of every element without a system value; the semantic index encodes the register and first component.
constexpr const char* RegisterSemantic = "BC250_R";

// Of the DXIL program kinds beyond the six the tokenized format shares, only these two come through a
// create-shader slot (shader-container.h).
constexpr uint32_t kDxilKindMesh = kDxilProgramKindMesh;
constexpr uint32_t kDxilKindAmplification = kDxilProgramKindAmplification;

Result Fail(Status status, std::string detail)
{
    Result r;
    r.status = status;
    r.detail = std::move(detail);
    return r;
}

uint32_t FirstComponent(uint32_t mask)
{
    for (uint32_t i = 0; i < 4; i++)
        if (mask & (1u << i))
            return i;
    return 0;
}

uint32_t ComponentCount(uint32_t mask)
{
    return uint32_t(std::popcount(mask & 0xfu));
}

// ---- System values ------------------------------------------------------------------------------------------

struct SysvalName
{
    const char* name;       // nullptr: no signature representation
    uint32_t d3dName;       // the D3D_NAME a signature chunk stores
    uint32_t index;         // fixed semantic index, or ~0u to count elements of the same name
};

// D3D10_SB_NAME (the DDI's SystemValue) to the signature representation. The tokenized format names every
// tessellation factor separately; signatures use one name and the semantic index, as fxc assigns it.
SysvalName LookupSysval(uint32_t sbName)
{
    switch (sbName)
    {
    case D3D10_SB_NAME_POSITION:                        return { "SV_Position", D3D_NAME_POSITION, 0 };
    case D3D10_SB_NAME_CLIP_DISTANCE:                   return { "SV_ClipDistance", D3D_NAME_CLIP_DISTANCE, ~0u };
    case D3D10_SB_NAME_CULL_DISTANCE:                   return { "SV_CullDistance", D3D_NAME_CULL_DISTANCE, ~0u };
    case D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX:       return { "SV_RenderTargetArrayIndex", D3D_NAME_RENDER_TARGET_ARRAY_INDEX, 0 };
    case D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX:            return { "SV_ViewportArrayIndex", D3D_NAME_VIEWPORT_ARRAY_INDEX, 0 };
    case D3D10_SB_NAME_VERTEX_ID:                       return { "SV_VertexID", D3D_NAME_VERTEX_ID, 0 };
    case D3D10_SB_NAME_PRIMITIVE_ID:                    return { "SV_PrimitiveID", D3D_NAME_PRIMITIVE_ID, 0 };
    case D3D10_SB_NAME_INSTANCE_ID:                     return { "SV_InstanceID", D3D_NAME_INSTANCE_ID, 0 };
    case D3D10_SB_NAME_IS_FRONT_FACE:                   return { "SV_IsFrontFace", D3D_NAME_IS_FRONT_FACE, 0 };
    case D3D10_SB_NAME_SAMPLE_INDEX:                    return { "SV_SampleIndex", D3D_NAME_SAMPLE_INDEX, 0 };
    case D3D11_SB_NAME_FINAL_QUAD_U_EQ_0_EDGE_TESSFACTOR: return { "SV_TessFactor", D3D_NAME_FINAL_QUAD_EDGE_TESSFACTOR, 0 };
    case D3D11_SB_NAME_FINAL_QUAD_V_EQ_0_EDGE_TESSFACTOR: return { "SV_TessFactor", D3D_NAME_FINAL_QUAD_EDGE_TESSFACTOR, 1 };
    case D3D11_SB_NAME_FINAL_QUAD_U_EQ_1_EDGE_TESSFACTOR: return { "SV_TessFactor", D3D_NAME_FINAL_QUAD_EDGE_TESSFACTOR, 2 };
    case D3D11_SB_NAME_FINAL_QUAD_V_EQ_1_EDGE_TESSFACTOR: return { "SV_TessFactor", D3D_NAME_FINAL_QUAD_EDGE_TESSFACTOR, 3 };
    case D3D11_SB_NAME_FINAL_QUAD_U_INSIDE_TESSFACTOR:  return { "SV_InsideTessFactor", D3D_NAME_FINAL_QUAD_INSIDE_TESSFACTOR, 0 };
    case D3D11_SB_NAME_FINAL_QUAD_V_INSIDE_TESSFACTOR:  return { "SV_InsideTessFactor", D3D_NAME_FINAL_QUAD_INSIDE_TESSFACTOR, 1 };
    case D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR: return { "SV_TessFactor", D3D_NAME_FINAL_TRI_EDGE_TESSFACTOR, 0 };
    case D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR: return { "SV_TessFactor", D3D_NAME_FINAL_TRI_EDGE_TESSFACTOR, 1 };
    case D3D11_SB_NAME_FINAL_TRI_W_EQ_0_EDGE_TESSFACTOR: return { "SV_TessFactor", D3D_NAME_FINAL_TRI_EDGE_TESSFACTOR, 2 };
    case D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR:     return { "SV_InsideTessFactor", D3D_NAME_FINAL_TRI_INSIDE_TESSFACTOR, 0 };
    // fxc gives an isoline's density index 0 and its detail index 1 (D3D11 engine code: the reverse).
    case D3D11_SB_NAME_FINAL_LINE_DETAIL_TESSFACTOR:    return { "SV_TessFactor", D3D_NAME_FINAL_LINE_DETAIL_TESSFACTOR, 1 };
    case D3D11_SB_NAME_FINAL_LINE_DENSITY_TESSFACTOR:   return { "SV_TessFactor", D3D_NAME_FINAL_LINE_DENSITY_TESSFACTOR, 0 };
    // DXIL only (ValidateSignature). A pixel program may read both perspective and linear barycentrics.
    case D3D12_SB_NAME_BARYCENTRICS:                    return { "SV_Barycentrics", D3D_NAME_BARYCENTRICS, ~0u };
    case D3D12_SB_NAME_SHADINGRATE:                     return { "SV_ShadingRate", D3D_NAME_SHADINGRATE, 0 };
    case D3D12_SB_NAME_CULLPRIMITIVE:                   return { "SV_CullPrimitive", D3D_NAME_CULLPRIMITIVE, 0 };
    default:                                            return { nullptr, D3D_NAME_UNDEFINED, 0 };
    }
}

// ---- Program scan -----------------------------------------------------------------------------------------------

struct OutputDecl
{
    uint32_t reg;
    uint32_t mask;
    uint32_t stream;
    uint32_t claimed;
};

struct ProgramInfo
{
    uint32_t type = 0;
    uint32_t major = 0;
    uint32_t minor = 0;
    uint32_t length = 0;
    bool dxil = false;
    // DXBC: dcl_output* on o#, with the dcl_stream block around them. DXIL: the rows of the metadata's output
    // elements with their streams, filled only to derive streams.
    std::vector<OutputDecl> outputs;
    std::vector<std::pair<uint32_t, uint32_t>> inputUse;   // (register, mask) of v#, vicp# declarations
    std::vector<std::pair<uint32_t, uint32_t>> patchUse;   // (register, mask) of vpc# declarations
};

// The operand of a declaration: type, 4-component mask (0 when not in mask mode) and the last immediate index.
struct DeclOperand
{
    uint32_t type = ~0u;
    uint32_t mask = 0;
    uint32_t reg = ~0u;
};

bool ParseDeclOperand(const UINT* instr, uint32_t length, DeclOperand* operand)
{
    uint32_t i = 1;

    // Extended opcode tokens
    if (DECODE_IS_D3D10_SB_OPCODE_EXTENDED(instr[0]))
    {
        while (i < length && DECODE_IS_D3D10_SB_OPCODE_EXTENDED(instr[i]))
            i++;
        i++;
    }

    if (i >= length)
        return false;

    UINT token = instr[i++];
    operand->type = uint32_t(DECODE_D3D10_SB_OPERAND_TYPE(token));

    if (DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(token) == D3D10_SB_OPERAND_4_COMPONENT
            && DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(token) == D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE)
        operand->mask = uint32_t(DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(token)) >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;

    // Extended operand tokens
    if (DECODE_IS_D3D10_SB_OPERAND_EXTENDED(token))
    {
        while (i < length && DECODE_IS_D3D10_SB_OPERAND_EXTENDED(instr[i]))
            i++;
        i++;
    }

    uint32_t dims = uint32_t(DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(token));

    for (uint32_t d = 0; d < dims; d++)
    {
        if (DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(d, token) != D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
            return false;
        if (i >= length)
            return false;
        operand->reg = instr[i++];
    }

    return true;
}

// Walks the instructions within LenTok. Refuses class linkage and anything that does not parse.
Result ScanProgram(const UINT* code, ProgramInfo* info)
{
    uint32_t stream = 0;

    for (uint32_t pos = 2; pos < info->length;)
    {
        const UINT* instr = &code[pos];
        uint32_t remaining = info->length - pos;
        auto opcode = DECODE_D3D10_SB_OPCODE_TYPE(instr[0]);
        uint32_t length;

        if (opcode == D3D10_SB_OPCODE_CUSTOMDATA)
        {
            if (remaining < 2)
                return Fail(Status::InvalidArgument, "custom data block past the program length");
            length = instr[1];
            if (length < 2)
                return Fail(Status::InvalidArgument, "custom data block shorter than its header");
        }
        else
        {
            length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(instr[0]);
            if (!length)
                return Fail(Status::InvalidArgument, "instruction of length 0 at token " + std::to_string(pos));
        }

        if (length > remaining)
            return Fail(Status::InvalidArgument, "instruction past the program length at token " + std::to_string(pos));

        switch (opcode)
        {
        // Class linkage (interfaces, function tables, fcall): no DDI field describes it (the IFCE chunk), and
        // D3D12 has no class linkage.
        case D3D11_SB_OPCODE_DCL_FUNCTION_BODY:
        case D3D11_SB_OPCODE_DCL_FUNCTION_TABLE:
        case D3D11_SB_OPCODE_DCL_INTERFACE:
        case D3D11_SB_OPCODE_INTERFACE_CALL:
            return Fail(Status::Unsupported, "class linkage (interfaces) at token " + std::to_string(pos));

        case D3D11_SB_OPCODE_DCL_STREAM:
        {
            DeclOperand op;
            if (!ParseDeclOperand(instr, length, &op) || op.type != U(D3D11_SB_OPERAND_TYPE_STREAM) || op.reg > 3)
                return Fail(Status::InvalidArgument, "malformed dcl_stream at token " + std::to_string(pos));
            stream = op.reg;
            break;
        }

        case D3D10_SB_OPCODE_DCL_OUTPUT:
        case D3D10_SB_OPCODE_DCL_OUTPUT_SGV:
        case D3D10_SB_OPCODE_DCL_OUTPUT_SIV:
        {
            DeclOperand op;
            if (!ParseDeclOperand(instr, length, &op))
                return Fail(Status::InvalidArgument, "malformed output declaration at token " + std::to_string(pos));
            if (op.type == U(D3D10_SB_OPERAND_TYPE_OUTPUT) && op.reg != ~0u)
                info->outputs.push_back({ op.reg, op.mask, stream, 0 });
            break;
        }

        case D3D10_SB_OPCODE_DCL_INPUT:
        case D3D10_SB_OPCODE_DCL_INPUT_SGV:
        case D3D10_SB_OPCODE_DCL_INPUT_SIV:
        case D3D10_SB_OPCODE_DCL_INPUT_PS:
        case D3D10_SB_OPCODE_DCL_INPUT_PS_SGV:
        case D3D10_SB_OPCODE_DCL_INPUT_PS_SIV:
        {
            DeclOperand op;
            if (!ParseDeclOperand(instr, length, &op))
                return Fail(Status::InvalidArgument, "malformed input declaration at token " + std::to_string(pos));
            if ((op.type == U(D3D10_SB_OPERAND_TYPE_INPUT) || op.type == U(D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT))
                    && op.reg != ~0u)
                info->inputUse.emplace_back(op.reg, op.mask);
            else if (op.type == U(D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT) && op.reg != ~0u)
                info->patchUse.emplace_back(op.reg, op.mask);
            break;
        }

        default:
            break;
        }

        pos += length;
    }

    return {};
}

// ---- Signatures -------------------------------------------------------------------------------------------------

enum class SigRole
{
    Input,
    Output,
    PatchConstantOutput,    // hull
    PatchConstantInput,     // domain
};

Result ValidateSignature(const SignatureView& view, SigRole role, const ProgramInfo& program, const char* what,
        bool checkOverlap = true)
{
    if (view.count && !view.entries)
        return Fail(Status::InvalidArgument, std::string(what) + ": entries missing");

    bool gsOutput = role == SigRole::Output && program.type == U(D3D10_SB_GEOMETRY_SHADER) && program.major >= 5;
    const char* dxbc = program.dxil ? nullptr : "exists only in DXIL";

    for (UINT i = 0; i < view.count; i++)
    {
        const Entry& e = view.entries[i];
        std::string where = std::string(what) + " entry " + std::to_string(i);

        if (e.Stream > 3)
            return Fail(Status::InvalidArgument, where + ": stream " + std::to_string(e.Stream));
        if (e.Stream && !gsOutput)
            return Fail(Status::InvalidArgument, where + ": stream " + std::to_string(e.Stream) + " outside a gs_5 output");

        if (e.Register == Registerless)
            continue;       // declared by the program (depth, coverage, primitive ID); no chunk entry

        if (!(e.Mask & 0xfu) || (e.Mask & ~0xfu))
            return Fail(Status::InvalidArgument, where + ": mask " + std::to_string(e.Mask));

        uint32_t sv = uint32_t(e.SystemValue);
        if (dxbc && sv >= U(D3D12_SB_NAME_BARYCENTRICS) && sv <= U(D3D12_SB_NAME_CULLPRIMITIVE))
            return Fail(Status::Unsupported, where + ": system value " + std::to_string(sv) + " " + dxbc);
        if (sv != U(D3D10_SB_NAME_UNDEFINED) && !LookupSysval(sv).name)
            return Fail(Status::InvalidArgument, where + ": unknown system value " + std::to_string(sv));

        // 16- and 64-bit component types: dxc gives min16float the type FLOAT16 with minimum precision FLOAT_16.
        uint32_t type = uint32_t(e.RegisterComponentType);
        if (dxbc && type >= U(D3D10_SB_REGISTER_COMPONENT_UINT16) && type <= U(D3D10_SB_REGISTER_COMPONENT_FLOAT64))
            return Fail(Status::Unsupported, where + ": component type " + std::to_string(type) + " " + dxbc);
        if (type > U(D3D10_SB_REGISTER_COMPONENT_FLOAT64))
            return Fail(Status::InvalidArgument, where + ": unknown component type " + std::to_string(type));

        uint32_t precision = uint32_t(e.MinPrecision);
        bool isFloat = type == U(D3D10_SB_REGISTER_COMPONENT_FLOAT32) || type == U(D3D10_SB_REGISTER_COMPONENT_UNKNOWN)
            || type == U(D3D10_SB_REGISTER_COMPONENT_FLOAT16);
        bool precisionOk = precision == U(D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT)
            || (isFloat && (precision == U(D3D11_SB_OPERAND_MIN_PRECISION_FLOAT_16) || precision == U(D3D11_SB_OPERAND_MIN_PRECISION_FLOAT_2_8)))
            || ((type == U(D3D10_SB_REGISTER_COMPONENT_SINT32) || type == U(D3D10_SB_REGISTER_COMPONENT_SINT16))
                    && precision == U(D3D11_SB_OPERAND_MIN_PRECISION_SINT_16))
            || ((type == U(D3D10_SB_REGISTER_COMPONENT_UINT32) || type == U(D3D10_SB_REGISTER_COMPONENT_UINT16))
                    && precision == U(D3D11_SB_OPERAND_MIN_PRECISION_UINT_16));
        if (!precisionOk)
            return Fail(Status::InvalidArgument, where + ": minimum precision " + std::to_string(precision)
                    + " with component type " + std::to_string(type));

        // Two entries on the same components would get the same name.
        for (UINT j = 0; checkOverlap && j < i; j++)
        {
            const Entry& o = view.entries[j];
            if (o.Register == e.Register && o.Stream == e.Stream && (o.Mask & e.Mask & 0xfu))
                return Fail(Status::InvalidArgument, where + ": overlaps entry " + std::to_string(j));
        }
    }

    return {};
}

bool SameEntry(const Entry& a, const Entry& b)
{
    return a.Register == b.Register && a.Mask == b.Mask && a.Stream == b.Stream && a.SystemValue == b.SystemValue
        && a.RegisterComponentType == b.RegisterComponentType && a.MinPrecision == b.MinPrecision;
}

// BD-286: an older dxc writes a mesh vertex array without a struct (`out vertices float4 v[4] : SV_POSITION`) as
// one metadata element of one row with the semantic indices {0, 1, 2, 3}, and its OSG1 repeats that row once per
// index. The runtime passes the repeated rows as DDI entries, equal in every field; dxc 1.8.2502 writes one entry
// for the same source. A repeat is dropped only when the program's own metadata proves that the entries are rows
// of that one element: an element of one row on the entry's register, stream and components (startCol and cols
// give the mask) whose index list has a place for this repeat. Equal entries without such an element (two
// elements on the same components) are kept, and ValidateSignature refuses them; so is a partial overlap.
// MetadataNames gives the kept entry the element's first index. A geometry output is not merged (BuildContainer).
// Returns true when it dropped an entry; *out then holds the merged entries.
bool MergeRepeatedEntries(const SignatureView& view, const std::vector<dxil::Element>& elements,
        std::vector<Entry>* out)
{
    out->clear();
    if (!view.count || !view.entries)
        return false;
    bool dropped = false;
    for (UINT i = 0; i < view.count; i++)
    {
        const Entry& e = view.entries[i];
        size_t earlier = 0;
        for (UINT j = 0; e.Register != Registerless && j < i; j++)
            earlier += SameEntry(view.entries[j], e) ? 1 : 0;
        bool proven = earlier && std::any_of(elements.begin(), elements.end(), [&](const dxil::Element& el) {
            return el.rows == 1 && el.startRow >= 0 && uint32_t(el.startRow) == e.Register && el.startCol >= 0
                && el.cols >= 1 && el.startCol + el.cols <= 4
                && uint32_t(((1u << el.cols) - 1u) << el.startCol) == (e.Mask & 0xfu)
                && el.stream == e.Stream && el.indices.size() > earlier;
        });
        if (proven)
            dropped = true;
        else
            out->push_back(e);
    }
    return dropped;
}

struct Named
{
    Entry entry;
    std::string name;
    uint32_t index = 0;
    uint32_t d3dName = D3D_NAME_UNDEFINED;
};

// Names every entry that has a register, in order. Validation has run.
std::vector<Named> NameSignature(const Entry* entries, UINT count, bool pixelOutput)
{
    std::vector<Named> named;
    std::array<uint32_t, 32> counts = {};   // per D3D_NAME below 32, for system values numbered by occurrence

    for (UINT i = 0; i < count; i++)
    {
        const Entry& e = entries[i];

        if (e.Register == Registerless)
            continue;

        Named n;
        n.entry = e;

        if (pixelOutput && e.SystemValue == D3D10_SB_NAME_UNDEFINED)
        {
            n.name = "SV_Target";
            n.index = e.Register;
            n.d3dName = D3D_NAME_TARGET;
        }
        else if (e.SystemValue != D3D10_SB_NAME_UNDEFINED)
        {
            SysvalName sv = LookupSysval(uint32_t(e.SystemValue));
            n.name = sv.name;
            n.d3dName = sv.d3dName;
            n.index = sv.index == ~0u ? counts[sv.d3dName]++ : sv.index;
        }
        else
        {
            // gs_5 streams 1 to 3 reuse registers of stream 0. vkd3d-proton 7bfcd7f0 resolves stream-output
            // entries by name and index alone (libs/vkd3d-shader/dxil.c, dxil_output_remap: "TODO: Stream index
            // matching?"; the fork branch amdgpu-wddm/so-hole-fix compares the stream too), so those streams get
            // names of their own. Only stream 0 links to a pixel program (libs/vkd3d/state.c,
            // vkd3d_validate_shader_io_signatures), and it keeps BC250_R.
            n.name = e.Stream ? "BC250_S" + std::to_string(e.Stream) + "R" : std::string(RegisterSemantic);
            n.index = e.Register * 4 + FirstComponent(e.Mask);
        }

        named.push_back(std::move(n));
    }

    return named;
}

// Metadata naming (shader-container.h, Slot): each entry takes the semantic name and index of the program's own dx.entryPoints element on
// its register and first component, which is what dxc wrote into the original container. Everything else in the
// chunk entry stays the DDI's, so only the name changes. An entry with no element of this program keeps the
// synthetic name NameSignature gave it: the DDI signature may be a superset of what this program declares, and an
// element the program does not have takes part in no linkage.
void MetadataNames(const std::vector<dxil::Element>& elements, std::vector<Named>& named)
{
    for (Named& n : named)
    {
        const uint32_t first = FirstComponent(n.entry.Mask);
        for (const dxil::Element& e : elements)
        {
            if (e.startRow < 0 || e.startCol < 0 || int32_t(first) < e.startCol
                    || int32_t(first) >= e.startCol + int32_t(e.cols) || e.stream != n.entry.Stream
                    || n.entry.Register < uint32_t(e.startRow)
                    || n.entry.Register - uint32_t(e.startRow) >= e.rows)
                continue;
            const uint32_t row = n.entry.Register - uint32_t(e.startRow);
            if (row >= e.indices.size())
                continue;
            // Keep canonical SV_* names for system values and pixel targets: dxilconv from D3DAssemble may
            // record non-canonical names (such as "POSITION" or "") while NameSignature already assigned the
            // canonical SV_* name from the DDI SystemValue.
            if (n.entry.SystemValue == D3D10_SB_NAME_UNDEFINED && n.d3dName != D3D_NAME_TARGET && !e.name.empty())
                n.name = e.name;
            n.index = e.indices[row];
            break;
        }
    }
}

// The runtime's entries may carry no stream (the D3D11 DDI has none; whether the D3D12 runtime fills Stream is
// not yet measured). When every entry of a gs_5 output signature says 0, each takes the first dcl_stream block
// whose output declarations cover its register and components and have not given them to an earlier entry (DXIL:
// the first such metadata output element). The compilers reuse registers across streams, so the register alone is
// not enough.
void DeriveOutputStreams(ProgramInfo& program, std::vector<Entry>& entries)
{
    for (Entry& e : entries)
    {
        uint32_t mask = e.Mask & 0xfu;

        if (e.Register == Registerless)
            continue;

        for (OutputDecl& d : program.outputs)
        {
            if (d.reg == e.Register && (d.mask & mask) && !(d.claimed & mask))
            {
                e.Stream = BYTE(d.stream);
                d.claimed |= mask;
                break;
            }
        }
    }
}

// ---- DXIL ------------------------------------------------------------------------------------------------------

// The DXIL part as the DDI passes it: DxilProgramHeader (ProgramVersion, SizeInUint32 counting the whole part),
// DxilBitcodeHeader ("DXIL", DxilVersion, BitcodeOffset from the "DXIL" magic, BitcodeSize), the bitcode.
// dxil-spirv reads the same fields (dxil_parser.cpp, parse_dxil).
Result CheckDxilProgram(const UINT* code, const ProgramInfo& program, Slot slot)
{
    std::string version = std::to_string(program.major) + "." + std::to_string(program.minor);
    if (program.major != 6)
        return Fail(Status::Unsupported, "shader model " + version);
    // Kinds 0 to 5 are pixel to compute, as in the tokenized format, and each has a slot of its own. Mesh (13)
    // and amplification (14) come only through pfnCreateMeshShader and pfnCreateAmplificationShader. The rest
    // (libraries, ray tracing, node programs) do not come through a create-shader slot at all.
    const uint32_t expected = slot == Slot::Mesh ? kDxilKindMesh
                            : slot == Slot::Amplification ? kDxilKindAmplification
                            : U(D3D11_SB_COMPUTE_SHADER);
    const bool kind_ok = slot == Slot::Standard ? program.type <= expected : program.type == expected;
    if (!kind_ok)
        return Fail(Status::Unsupported, "DXIL program kind " + std::to_string(program.type) + ", shader model " + version);
    if (program.length < 6)
        return Fail(Status::InvalidArgument, "DXIL program of " + std::to_string(program.length)
                + " DWORDs, shorter than its header");

    const uint8_t* bitcode;
    size_t size;
    if (!dxil::ProgramBitcode(reinterpret_cast<const uint8_t*>(code), size_t(program.length) * 4u, &bitcode, &size))
        return Fail(Status::InvalidArgument, "DXIL program header: no DXIL magic, or bitcode not within SizeInUint32");
    return {};
}

// The signatures in the metadata of a DXIL part of size bytes.
Result ReadDxilSignatures(const uint8_t* part, size_t size, dxil::Signatures* signatures)
{
    const uint8_t* bitcode;
    size_t bitcodeSize;
    std::string error = "no DXIL program";
    if (!dxil::ProgramBitcode(part, size, &bitcode, &bitcodeSize)
            || !dxil::ReadSignatures(bitcode, bitcodeSize, signatures, &error))
        return Fail(Status::Unsupported, "DXIL metadata: " + error);
    return {};
}

// The rows of the metadata's output elements, in element order: the declarations DeriveOutputStreams takes
// streams from.
void DxilOutputDecls(const dxil::Signatures& signatures, ProgramInfo& program)
{
    for (const dxil::Element& e : signatures.output)
    {
        if (e.startRow < 0 || e.startCol < 0 || e.startCol + e.cols > 4)
            continue;
        uint32_t mask = ((1u << e.cols) - 1u) << uint32_t(e.startCol);
        for (uint32_t r = 0; r < e.rows; r++)
            program.outputs.push_back({ uint32_t(e.startRow) + r, mask, e.stream, 0 });
    }
}

uint32_t Rd32(const uint8_t* p)
{
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// The DXIL part of a container BuildContainer wrote: its last chunk. Bounded by the container's own size.
Result DxilPart(const Container& container, const uint8_t** part, uint32_t* size)
{
    const std::vector<uint8_t>& b = container.bytes;
    uint32_t count = b.size() >= 32 ? Rd32(&b[28]) : 0u;
    uint64_t offset = count && 32ull + 4ull * count <= b.size() ? Rd32(&b[32 + 4 * (count - 1)]) : ~0ull;
    if (offset > b.size() || b.size() - offset < 8u || std::memcmp(&b[size_t(offset)], "DXIL", 4)
            || Rd32(&b[size_t(offset) + 4]) > b.size() - offset - 8u)
        return Fail(Status::InvalidArgument, "not a container of BuildContainer with a DXIL part");
    *part = &b[size_t(offset) + 8];
    *size = Rd32(&b[size_t(offset) + 4]);
    return {};
}

// The semantic of an output entry of a DXIL container, from the metadata of its DXIL part. dxil-spirv passes the
// stream-output remapper the metadata name and semantic index of each output element (dxil_converter.cpp,
// emit_stage_output_variables), and vkd3d-proton compares the declaration with those (dxil.c, dxil_output_remap).
Result DxilOutputSemantic(const Container& container, const Entry& entry, Semantic* semantic)
{
    const uint8_t* part = nullptr;
    uint32_t partSize = 0;
    if (Result r = DxilPart(container, &part, &partSize); !r)
        return r;

    dxil::Signatures signatures;
    if (Result r = ReadDxilSignatures(part, partSize, &signatures); !r)
        return r;

    uint32_t first = FirstComponent(entry.Mask);
    for (const dxil::Element& e : signatures.output)
    {
        if (e.startRow < 0 || e.startCol < 0 || e.stream != entry.Stream
                || int32_t(first) < e.startCol || int32_t(first) >= e.startCol + int32_t(e.cols)
                || entry.Register < uint32_t(e.startRow) || entry.Register - uint32_t(e.startRow) >= e.rows)
            continue;
        const uint32_t row = entry.Register - uint32_t(e.startRow);
        if (row >= e.indices.size())
            continue;
        semantic->name = e.name;
        semantic->index = e.indices[row];
        return {};
    }
    return Fail(Status::InvalidArgument, "no DXIL output element on register " + std::to_string(entry.Register)
            + " component " + std::to_string(first) + " stream " + std::to_string(entry.Stream));
}

void Put32(std::vector<uint8_t>& out, uint32_t value)
{
    uint8_t bytes[4];
    std::memcpy(bytes, &value, 4);
    out.insert(out.end(), bytes, bytes + 4);
}

void Set32(std::vector<uint8_t>& out, size_t offset, uint32_t value)
{
    std::memcpy(&out[offset], &value, 4);
}

// Header (magic, checksum, version 1, file size, chunk count, chunk offsets), then the chunks, then the checksum.
void WriteContainer(const std::vector<std::vector<uint8_t>>& chunks, std::vector<uint8_t>& out)
{
    uint32_t chunkCount = uint32_t(chunks.size());
    uint32_t fileSize = 32 + 4 * chunkCount;
    for (const auto& c : chunks)
        fileSize += uint32_t(c.size());

    out.reserve(fileSize);
    PutTag(out, "DXBC");
    out.resize(20, 0);
    Put32(out, 1);
    Put32(out, fileSize);
    Put32(out, chunkCount);

    uint32_t offset = 32 + 4 * chunkCount;
    for (const auto& c : chunks)
    {
        Put32(out, offset);
        offset += uint32_t(c.size());
    }
    for (const auto& c : chunks)
        out.insert(out.end(), c.begin(), c.end());

    DxbcChecksum(out.data(), out.size(), &out[4]);
}

uint32_t UsedMask(const std::vector<std::pair<uint32_t, uint32_t>>& uses, uint32_t reg)
{
    uint32_t mask = 0;
    for (const auto& u : uses)
        if (u.first == reg)
            mask |= u.second;
    return mask;
}

// One ISG1/OSG1/PSG1 chunk: header, entry count, 8, eight DWORDs per entry (stream, name offset, semantic index,
// system value, component type, register, mask with the read/write mask in byte 1, minimum precision), then the
// names, padded to a DWORD. Name offsets count from the entry count.
std::vector<uint8_t> WriteSignatureChunk(const char tag[4], const std::vector<Named>& named, bool input,
        const std::vector<std::pair<uint32_t, uint32_t>>* uses)
{
    std::vector<uint8_t> chunk;
    PutTag(chunk, tag);
    Put32(chunk, 0);                        // chunk size, set below

    const size_t data = chunk.size();
    Put32(chunk, uint32_t(named.size()));
    Put32(chunk, 8);

    std::vector<size_t> nameFields;

    for (const Named& n : named)
    {
        const Entry& e = n.entry;
        uint32_t mask = e.Mask & 0xfu;
        // Inputs: the components the program declares (fxc's "used"); without a program scan, all of them.
        // Outputs: no component is marked as never written.
        uint32_t rw = input ? (uses ? (mask & UsedMask(*uses, e.Register)) : mask) : 0u;
        uint32_t type = e.RegisterComponentType == D3D10_SB_REGISTER_COMPONENT_UNKNOWN
            ? uint32_t(D3D10_SB_REGISTER_COMPONENT_FLOAT32) : uint32_t(e.RegisterComponentType);

        Put32(chunk, e.Stream);
        nameFields.push_back(chunk.size());
        Put32(chunk, 0);
        Put32(chunk, n.index);
        Put32(chunk, n.d3dName);
        Put32(chunk, type);
        Put32(chunk, e.Register);
        Put32(chunk, mask | (rw << 8));
        Put32(chunk, uint32_t(e.MinPrecision));
    }

    for (size_t i = 0; i < named.size(); i++)
    {
        Set32(chunk, nameFields[i], uint32_t(chunk.size() - data));
        chunk.insert(chunk.end(), named[i].name.begin(), named[i].name.end());
        chunk.push_back(0);
    }

    while (chunk.size() % 4)
        chunk.push_back(0);

    Set32(chunk, 4, uint32_t(chunk.size() - data));
    return chunk;
}

// ---- MD5 and the container checksum -------------------------------------------------------------------------------

class Md5
{
public:
    void Update(const uint8_t* data, size_t size)
    {
        size_t offset = m_size % 64;
        m_size += size;

        if (offset)
        {
            size_t n = std::min(size, 64 - offset);
            std::memcpy(&m_block[offset], data, n);
            data += n;
            size -= n;
            if (offset + n == 64)
                Block(m_block.data());
        }

        for (; size >= 64; data += 64, size -= 64)
            Block(data);

        if (size)
            std::memcpy(m_block.data(), data, size);
    }

    // The state as a digest, without MD5's own finalisation (the container checksum pads by itself).
    void Digest(uint8_t digest[16]) const
    {
        for (uint32_t i = 0; i < 4; i++)
            std::memcpy(&digest[4 * i], &m_state[i], 4);
    }

private:
    void Block(const uint8_t* data)
    {
        static constexpr uint8_t shifts[64] = {
            7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
            5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
            4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
            6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
        };
        static constexpr uint32_t constants[64] = {
            0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
            0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
            0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
            0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
            0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
            0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
            0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
            0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
        };

        uint32_t words[16];
        for (uint32_t i = 0; i < 16; i++)
            words[i] = uint32_t(data[4 * i]) | uint32_t(data[4 * i + 1]) << 8
                    | uint32_t(data[4 * i + 2]) << 16 | uint32_t(data[4 * i + 3]) << 24;

        uint32_t a = m_state[0], b = m_state[1], c = m_state[2], d = m_state[3];

        for (uint32_t i = 0; i < 64; i++)
        {
            uint32_t f, g;
            if (i < 16)
            {
                f = (b & c) | (~b & d);
                g = i;
            }
            else if (i < 32)
            {
                f = (d & b) | (~d & c);
                g = (5 * i + 1) % 16;
            }
            else if (i < 48)
            {
                f = b ^ c ^ d;
                g = (3 * i + 5) % 16;
            }
            else
            {
                f = c ^ (b | ~d);
                g = (7 * i) % 16;
            }

            f += a + constants[i] + words[g];
            a = d;
            d = c;
            c = b;
            b += std::rotl(f, shifts[i]);
        }

        m_state[0] += a;
        m_state[1] += b;
        m_state[2] += c;
        m_state[3] += d;
    }

    std::array<uint8_t, 64> m_block = {};
    uint64_t m_size = 0;
    std::array<uint32_t, 4> m_state = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u };
};

} // namespace

bool MergeRepeatedSignatureEntries(const SignatureView& view, const std::vector<dxil::Element>& elements,
        std::vector<Entry>* out)
{
    return MergeRepeatedEntries(view, elements, out);
}

Semantic ResolveMetadataSignatureName(const Entry& entry, bool pixelOutput,
        const std::vector<dxil::Element>& elements)
{
    std::vector<Named> named = NameSignature(&entry, 1, pixelOutput);
    MetadataNames(elements, named);
    if (named.empty())
        return {};
    return { std::move(named[0].name), named[0].index };
}

void DxbcChecksum(const uint8_t* data, size_t size, uint8_t digest[16])
{
    // The checksum covers everything after itself: the version field on.
    constexpr size_t Skip = 20;
    static constexpr uint8_t padding[64] = { 0x80 };

    std::memset(digest, 0, 16);
    if (size < Skip)
        return;

    const uint8_t* bytes = data + Skip;
    size -= Skip;

    uint32_t bits = uint32_t(size) * 8u;
    uint32_t magic = (bits >> 2) | 1u;
    uint8_t a[4], b[4];
    std::memcpy(a, &bits, 4);
    std::memcpy(b, &magic, 4);

    size_t remainder = size % 64;
    size_t paddingSize = 64 - remainder;

    Md5 md5;
    md5.Update(bytes, size - remainder);

    // Not MD5's finalisation: the bit count leads the last block, or fills a block of its own.
    if (remainder >= 56)
    {
        md5.Update(&bytes[size - remainder], remainder);
        md5.Update(padding, paddingSize);
        md5.Update(a, 4);
        md5.Update(padding + 4, 64 - 8);
        md5.Update(b, 4);
    }
    else
    {
        md5.Update(a, 4);
        if (remainder)
            md5.Update(&bytes[size - remainder], remainder);
        md5.Update(padding, paddingSize - 8);
        md5.Update(b, 4);
    }

    md5.Digest(digest);
}

// BuildContainer; merge is false on the pass after MergeRepeatedEntries, so that entries it kept (no proof in the
// metadata) are not merged by a second pass but refused by ValidateSignature.
static Result BuildProgramContainer(const ProgramDesc& desc, Container* container, bool merge)
{
    container->bytes.clear();
    container->output.clear();
    container->programType = ~0u;

    if (!desc.code || desc.codeCapacity < 2)
        return Fail(Status::InvalidArgument, "no program, or fewer than two readable DWORDs");

    ProgramInfo program;
    UINT version = desc.code[0];
    program.length = desc.code[1];
    program.type = uint32_t(DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(version));
    program.major = uint32_t(DECODE_D3D10_SB_TOKENIZED_PROGRAM_MAJOR_VERSION(version));
    program.minor = uint32_t(DECODE_D3D10_SB_TOKENIZED_PROGRAM_MINOR_VERSION(version));

    if (program.length < 2)
        return Fail(Status::InvalidArgument, "LenTok " + std::to_string(program.length) + " below 2");
    if (program.length > desc.codeCapacity)
        return Fail(Status::InvalidArgument, "LenTok " + std::to_string(program.length) + " past the "
                + std::to_string(desc.codeCapacity) + " readable DWORDs");

    // DXIL's program header has the same two DWORDs; its major version is 6 or more.
    program.dxil = program.major >= 6;
    bool tessellation = program.type == U(D3D11_SB_HULL_SHADER) || program.type == U(D3D11_SB_DOMAIN_SHADER);
    // A mesh program's primitive output signature goes to PSG1, which is where dxc writes it and where the engine
    // reads it (vkd3d-proton state.c, vkd3d_shader_parse_patch_constant_signature for the mesh stage).
    bool primitiveOutput = desc.slot == Slot::Mesh;
    if (program.dxil)
    {
        if (Result r = CheckDxilProgram(desc.code, program, desc.slot); !r)
            return r;

        // Repeated rows of one DXIL element (MergeRepeatedEntries) become one entry, in one pass only. Not the
        // output of a geometry program: when the runtime gives every entry stream 0, rows of different streams on
        // the same register look the same, and DeriveOutputStreams below tells them apart.
        dxil::Signatures metadata;
        std::vector<Entry> input, output, patchConstant;
        bool mergedInput = false, mergedOutput = false, mergedPatch = false;
        if (merge)
        {
            if (Result r = ReadDxilSignatures(reinterpret_cast<const uint8_t*>(desc.code), program.length * 4u,
                    &metadata); !r)
                return r;
            mergedInput = MergeRepeatedEntries(desc.input, metadata.input, &input);
            mergedOutput = program.type != U(D3D10_SB_GEOMETRY_SHADER)
                && MergeRepeatedEntries(desc.output, metadata.output, &output);
            mergedPatch = MergeRepeatedEntries(desc.patchConstant, metadata.patchConstant, &patchConstant);
        }
        if (mergedInput || mergedOutput || mergedPatch)
        {
            ProgramDesc merged = desc;
            if (mergedInput)
                merged.input = { input.data(), UINT(input.size()) };
            if (mergedOutput)
                merged.output = { output.data(), UINT(output.size()) };
            if (mergedPatch)
                merged.patchConstant = { patchConstant.data(), UINT(patchConstant.size()) };
            return BuildProgramContainer(merged, container, false);
        }
    }
    else
    {
        if (desc.slot != Slot::Standard)
            return Fail(Status::Unsupported, "a mesh or amplification program is DXIL only, version "
                    + std::to_string(program.major) + "." + std::to_string(program.minor));
        if (program.type > U(D3D11_SB_COMPUTE_SHADER))
            return Fail(Status::InvalidArgument, "program type " + std::to_string(program.type));

        bool sm4 = program.major == 4 && program.minor <= 1;
        bool sm5 = program.major == 5 && program.minor <= 1;
        if (!(sm5 || (sm4 && !tessellation)))
            return Fail(Status::Unsupported, "program type " + std::to_string(program.type) + " version "
                    + std::to_string(program.major) + "." + std::to_string(program.minor));
    }

    if (program.type == U(D3D11_SB_COMPUTE_SHADER) && (desc.input.count || desc.output.count || desc.patchConstant.count))
        return Fail(Status::InvalidArgument, "signatures on a compute program");
    if (!tessellation && !primitiveOutput && desc.patchConstant.count)
        return Fail(Status::InvalidArgument,
                "patch-constant signature outside a hull, domain or mesh program");

    // DXIL is not scanned: its signature chunks are not read by the engine's DXIL front end (README), so the
    // read masks of inputs stay "all components".
    if (!program.dxil)
        if (Result r = ScanProgram(desc.code, &program); !r)
            return r;

    if (Result r = ValidateSignature(desc.input, SigRole::Input, program, "input"); !r)
        return r;
    bool isPixel = program.type == U(D3D10_SB_PIXEL_SHADER);
    bool hasStreams = program.type == U(D3D10_SB_GEOMETRY_SHADER) && program.major >= 5;
    bool deriveStreams = hasStreams && std::none_of(desc.output.entries, desc.output.entries + desc.output.count,
            [](const Entry& e) { return e.Stream != 0; });

    // Without streams, entries of different streams may share components; the overlap check waits for them.
    if (Result r = ValidateSignature(desc.output, SigRole::Output, program, "output", !deriveStreams); !r)
        return r;
    SigRole pcRole = program.type == U(D3D11_SB_HULL_SHADER) || primitiveOutput ? SigRole::PatchConstantOutput
                                                                                 : SigRole::PatchConstantInput;
    if (Result r = ValidateSignature(desc.patchConstant, pcRole, program,
            primitiveOutput ? "primitive output" : "patch constant"); !r)
        return r;

    // Streams of a gs_5 output signature, unless the runtime passed them.
    std::vector<Entry> output(desc.output.entries, desc.output.entries + desc.output.count);
    if (deriveStreams)
    {
        if (program.dxil)
        {
            dxil::Signatures signatures;
            if (Result r = ReadDxilSignatures(reinterpret_cast<const uint8_t*>(desc.code), program.length * 4u, &signatures); !r)
                return r;
            DxilOutputDecls(signatures, program);
        }
        DeriveOutputStreams(program, output);

        // Derived streams must still name each component once.
        SignatureView derived = { output.data(), UINT(output.size()) };
        if (Result r = ValidateSignature(derived, SigRole::Output, program, "output (derived streams)"); !r)
            return r;
    }

    std::vector<Named> inputNames = NameSignature(desc.input.entries, desc.input.count, false);
    std::vector<Named> outputNames = NameSignature(output.data(), UINT(output.size()), isPixel);
    std::vector<Named> patchNames = NameSignature(desc.patchConstant.entries, desc.patchConstant.count, false);

    // A DXIL program is linked by semantic name (shader-container.h, Slot). The inputs of a vertex program keep
    // their synthetic names, which are what InputLayoutSemantic gives the input layout.
    if (program.dxil)
    {
        dxil::Signatures signatures;
        if (Result r = ReadDxilSignatures(reinterpret_cast<const uint8_t*>(desc.code), program.length * 4u,
                &signatures); !r)
            return r;
        if (desc.slot != Slot::Standard || program.type != U(D3D10_SB_VERTEX_SHADER))
            MetadataNames(signatures.input, inputNames);
        MetadataNames(signatures.output, outputNames);
        MetadataNames(signatures.patchConstant, patchNames);
    }

    std::vector<std::vector<uint8_t>> chunks;
    chunks.push_back(WriteSignatureChunk("ISG1", inputNames, true, program.dxil ? nullptr : &program.inputUse));
    chunks.push_back(WriteSignatureChunk("OSG1", outputNames, false, nullptr));
    if (tessellation || primitiveOutput)
        chunks.push_back(WriteSignatureChunk("PSG1", patchNames, program.type == U(D3D11_SB_DOMAIN_SHADER),
                program.dxil ? nullptr : &program.patchUse));

    // Program chunk: tag, byte size, the tokens (or the DXIL part) unchanged
    std::vector<uint8_t> code;
    PutTag(code, program.dxil ? "DXIL" : program.major >= 5 ? "SHEX" : "SHDR");
    uint32_t codeSize = program.length * uint32_t(sizeof(UINT));
    Put32(code, codeSize);
    const uint8_t* tokens = reinterpret_cast<const uint8_t*>(desc.code);
    code.insert(code.end(), tokens, tokens + codeSize);
    chunks.push_back(std::move(code));

    WriteContainer(chunks, container->bytes);

    container->programType = program.type;
    container->dxil = program.dxil;
    for (const Named& n : outputNames)
        container->output.push_back(n.entry);

    return {};
}

Result BuildContainer(const ProgramDesc& desc, Container* container)
{
    return BuildProgramContainer(desc, container, true);
}

Result BuildMeshLinkContainer(const Container& source, const SignatureView& input, const SignatureView& output,
        Container* container)
{
    container->bytes.clear();
    container->output.clear();
    container->programType = ~0u;
    container->dxil = false;

    const uint8_t* part = nullptr;
    uint32_t partSize = 0;
    if (Result r = DxilPart(source, &part, &partSize); !r)
        return r;
    if (partSize < 8)
        return Fail(Status::InvalidArgument, "DXIL part of " + std::to_string(partSize) + " bytes");

    ProgramInfo program;
    program.dxil = true;
    program.length = Rd32(part + 4);
    program.type = uint32_t(DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(Rd32(part)));
    program.major = uint32_t(DECODE_D3D10_SB_TOKENIZED_PROGRAM_MAJOR_VERSION(Rd32(part)));
    program.minor = uint32_t(DECODE_D3D10_SB_TOKENIZED_PROGRAM_MINOR_VERSION(Rd32(part)));
    if (program.length != partSize / 4u || partSize % 4u)
        return Fail(Status::InvalidArgument, "SizeInUint32 " + std::to_string(program.length)
                + " is not the DXIL part of " + std::to_string(partSize) + " bytes");
    // Only the pixel stage needs it: a mesh pipeline has an amplification, a mesh and a pixel program, and the
    // first two are already named from their metadata at their own create.
    if (program.type != U(D3D10_SB_PIXEL_SHADER))
        return Fail(Status::Unsupported, "mesh pipeline linkage of program kind " + std::to_string(program.type));
    if (Result r = CheckDxilProgram(reinterpret_cast<const UINT*>(part), program, Slot::Standard); !r)
        return r;
    dxil::Signatures signatures;
    if (Result r = ReadDxilSignatures(part, partSize, &signatures); !r)
        return r;
    // The pixel program's entries are the runtime's, which may repeat a row of one element (MergeRepeatedEntries).
    std::vector<Entry> inputMerged, outputMerged;
    SignatureView in = MergeRepeatedEntries(input, signatures.input, &inputMerged)
        ? SignatureView{ inputMerged.data(), UINT(inputMerged.size()) } : input;
    SignatureView out = MergeRepeatedEntries(output, signatures.output, &outputMerged)
        ? SignatureView{ outputMerged.data(), UINT(outputMerged.size()) } : output;
    if (Result r = ValidateSignature(in, SigRole::Input, program, "input"); !r)
        return r;
    if (Result r = ValidateSignature(out, SigRole::Output, program, "output"); !r)
        return r;

    std::vector<Named> inputNames = NameSignature(in.entries, in.count, false);
    std::vector<Named> outputNames = NameSignature(out.entries, out.count, true);
    MetadataNames(signatures.input, inputNames);
    MetadataNames(signatures.output, outputNames);

    std::vector<std::vector<uint8_t>> chunks;
    chunks.push_back(WriteSignatureChunk("ISG1", inputNames, true, nullptr));
    chunks.push_back(WriteSignatureChunk("OSG1", outputNames, false, nullptr));
    std::vector<uint8_t> code;
    PutTag(code, "DXIL");
    Put32(code, partSize);
    code.insert(code.end(), part, part + partSize);
    chunks.push_back(std::move(code));

    WriteContainer(chunks, container->bytes);
    container->programType = program.type;
    container->dxil = true;
    for (const Named& n : outputNames)
        container->output.push_back(n.entry);
    return {};
}

// ---- DXIL libraries ----------------------------------------------------------------------------------------------

namespace {

// The DXIL program kind of a library (DirectXShaderCompiler DxilConstants.h, ShaderKind::Library; the WDK's
// d3d12TokenizedProgramFormat.hpp reserves 6 to 12 for state objects).
constexpr uint32_t DxilLibraryKind = 6;

constexpr uint32_t Fourcc(char a, char b, char c, char d)
{
    return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 | uint32_t(uint8_t(d)) << 24;
}

} // namespace

size_t LibraryPayloadDwords(const UINT* payload)
{
    if (!payload)
        return 0;
    // A container: its size in bytes at byte 24, after the magic, the checksum and the version.
    if (payload[0] == Fourcc('D', 'X', 'B', 'C'))
        return (size_t(payload[6]) + 3u) / 4u;
    return payload[1];
}

static Result BuildStateObjectContainer(const UINT* payload, size_t capacity, Container* container,
                                       dxil::Signatures* metadata)
{
    container->bytes.clear();
    container->output.clear();
    container->programType = ~0u;
    container->dxil = false;

    if (!payload || capacity < 2)
        return Fail(Status::InvalidArgument, "no library, or fewer than two readable DWORDs");

    // A whole container: its DXIL part, and nothing else of it. Subobjects an RDAT part declares reach the driver as
    // DDI subobjects (DirectX-Specs Raytracing.md:9490-9498); keeping the part would declare them twice.
    const UINT* program = payload;
    size_t programCapacity = capacity;
    if (payload[0] == Fourcc('D', 'X', 'B', 'C'))
    {
        if (capacity < 8)
            return Fail(Status::InvalidArgument, "library container shorter than its header");
        uint64_t size = payload[6];
        uint64_t count = payload[7];
        if (size < 32 || size > uint64_t(capacity) * 4u || count > (size - 32) / 4)
            return Fail(Status::InvalidArgument, "library container size " + std::to_string(size) + " or part count "
                    + std::to_string(count) + " out of range");
        const UINT* found = nullptr;
        for (uint64_t i = 0; i < count; i++)
        {
            uint64_t offset = payload[8 + i];
            if (offset % 4 || offset < 32 + 4 * count || offset > size - 8)
                return Fail(Status::InvalidArgument, "library container part " + std::to_string(i) + " at "
                        + std::to_string(offset));
            const UINT* part = payload + offset / 4;
            uint64_t partSize = part[1];
            if (partSize > size - offset - 8)
                return Fail(Status::InvalidArgument, "library container part " + std::to_string(i) + " of "
                        + std::to_string(partSize) + " bytes");
            if (part[0] != Fourcc('D', 'X', 'I', 'L'))
                continue;
            if (partSize % 4)
                return Fail(Status::InvalidArgument, "library DXIL part of " + std::to_string(partSize) + " bytes");
            if (found)
                return Fail(Status::InvalidArgument, "library container with two DXIL parts");
            found = part + 2;
            programCapacity = size_t(partSize / 4);
        }
        if (!found)
            return Fail(Status::InvalidArgument, "library container without a DXIL part");
        program = found;
    }

    if (programCapacity < 6)
        return Fail(Status::InvalidArgument, "DXIL library shorter than its program header");
    UINT version = program[0];
    uint32_t length = program[1];
    uint32_t type = uint32_t(DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(version));
    uint32_t major = uint32_t(DECODE_D3D10_SB_TOKENIZED_PROGRAM_MAJOR_VERSION(version));
    uint32_t minor = uint32_t(DECODE_D3D10_SB_TOKENIZED_PROGRAM_MINOR_VERSION(version));
    if (major != 6 || (metadata ? !(type <= 5 || type == kDxilProgramKindMesh || type == kDxilProgramKindAmplification)
                              : type != DxilLibraryKind))
        return Fail(Status::Unsupported, "DXIL program kind " + std::to_string(type) + ", shader model "
                + std::to_string(major) + "." + std::to_string(minor) + " where a library was expected");
    if (length < 6 || length > programCapacity)
        return Fail(Status::InvalidArgument, "DXIL library SizeInUint32 " + std::to_string(length) + " outside 6 to "
                + std::to_string(programCapacity) + " readable DWORDs");
    // The rebuilt container's sizes are 32-bit: header, one part offset, part header.
    if (length > (UINT32_MAX - 44u) / 4u)
        return Fail(Status::Unsupported, "DXIL library of " + std::to_string(length) + " DWORDs");
    const uint8_t* bitcode;
    size_t bitcodeSize;
    if (!dxil::ProgramBitcode(reinterpret_cast<const uint8_t*>(program), size_t(length) * 4u, &bitcode, &bitcodeSize))
        return Fail(Status::InvalidArgument, "DXIL library header: no DXIL magic, or bitcode not within SizeInUint32");

    // The engine parses a library as a container with its DXIL part (dxil-spirv dxil_parser.cpp, parse_container);
    // a library has no signatures.
    std::vector<uint8_t> code;
    PutTag(code, "DXIL");
    uint32_t codeSize = length * uint32_t(sizeof(UINT));
    Put32(code, codeSize);
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(program);
    code.insert(code.end(), bytes, bytes + codeSize);
    std::vector<std::vector<uint8_t>> chunks;
    if (metadata)
    {
        std::string error;
        if (!dxil::ReadSignatures(bitcode, bitcodeSize, metadata, &error))
            return Fail(Status::InvalidArgument, error);
        for (const auto* elements : {&metadata->input, &metadata->output, &metadata->patchConstant})
            for (const auto& e : *elements) {
                if (e.componentType < 1 || e.componentType > 16)
                    return Fail(Status::Unsupported, "generic signature component type " + std::to_string(e.componentType));
                if (e.startCol < -1 || e.startCol > 3 || (e.startCol >= 0 && uint32_t(e.startCol) + e.cols > 4) || e.stream > 3)
                    return Fail(Status::InvalidArgument, "generic signature component or stream outside its register");
            }
        auto names = [native16 = metadata->nativeLowPrecision](const std::vector<dxil::Element>& elements) {
            std::vector<Named> out;
            for (const auto& e : elements) for (uint32_t row = 0; row < e.rows; ++row)
            {
                Named n{};
                n.name = e.name; n.index = e.indices[row];
                n.entry.Register = e.startRow < 0 ? ~0u : uint32_t(e.startRow) + row;
                n.entry.Mask = BYTE(((1u << e.cols) - 1) << (e.startCol < 0 ? 0 : e.startCol));
                n.entry.Stream = BYTE(e.stream);
                // DXIL ComponentType (dxil-spirv dxil.hpp), preserving width in the container signature.
                switch (e.componentType) {
                case 1: case 5: n.entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT32; break;
                case 2: n.entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_SINT16; break;
                case 3: n.entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT16; break;
                case 4: n.entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_SINT32; break;
                case 6: n.entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_SINT64; break;
                case 7: n.entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_UINT64; break;
                case 8: case 11: case 12: n.entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT16; break;
                case 10: case 15: case 16: n.entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT64; break;
                default: n.entry.RegisterComponentType = D3D10_SB_REGISTER_COMPONENT_FLOAT32; break;
                }
                n.entry.MinPrecision = static_cast<D3D11_SB_OPERAND_MIN_PRECISION>(e.componentType == 2 ? D3D_MIN_PRECISION_SINT_16 : e.componentType == 3
                    ? D3D_MIN_PRECISION_UINT_16 : e.componentType == 8 || e.componentType == 11 || e.componentType == 12
                    ? D3D_MIN_PRECISION_FLOAT_16 : D3D_MIN_PRECISION_DEFAULT);
                if (native16) n.entry.MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
                for (uint32_t value = 0; value != 256; ++value) {
                    const auto system = LookupSysval(value);
                    if (system.name && !_stricmp(system.name, e.name.c_str())) { n.d3dName = system.d3dName; break; }
                }
                if (!_stricmp(e.name.c_str(), "SV_Target")) n.d3dName = D3D_NAME_TARGET;
                else if (!_stricmp(e.name.c_str(), "SV_Depth")) n.d3dName = D3D_NAME_DEPTH;
                else if (!_stricmp(e.name.c_str(), "SV_DepthLessEqual")) n.d3dName = D3D_NAME_DEPTH_LESS_EQUAL;
                else if (!_stricmp(e.name.c_str(), "SV_DepthGreaterEqual")) n.d3dName = D3D_NAME_DEPTH_GREATER_EQUAL;
                else if (!_stricmp(e.name.c_str(), "SV_Coverage")) n.d3dName = D3D_NAME_COVERAGE;
                else if (!_stricmp(e.name.c_str(), "SV_StencilRef")) n.d3dName = D3D_NAME_STENCIL_REF;
                else if (!_stricmp(e.name.c_str(), "SV_InnerCoverage")) n.d3dName = D3D_NAME_INNER_COVERAGE;
                // Tessellation factors share semantic names across domains. The complete outer array has
                // four quad, three triangle or two isoline factors; the inner array has two or one.
                else if (!_stricmp(e.name.c_str(), "SV_TessFactor")) {
                    if (e.rows == 3) n.d3dName = D3D_NAME_FINAL_TRI_EDGE_TESSFACTOR;
                    else if (e.rows == 2) n.d3dName = n.index ? D3D_NAME_FINAL_LINE_DETAIL_TESSFACTOR : D3D_NAME_FINAL_LINE_DENSITY_TESSFACTOR;
                }
                else if (!_stricmp(e.name.c_str(), "SV_InsideTessFactor") && e.rows == 1)
                    n.d3dName = D3D_NAME_FINAL_TRI_INSIDE_TESSFACTOR;
                out.push_back(std::move(n));
            }
            // DXIL metadata is in declaration order; container signatures use the packed register order.
            std::stable_sort(out.begin(), out.end(), [](const Named& a, const Named& b) {
                if (a.entry.Stream != b.entry.Stream) return a.entry.Stream < b.entry.Stream;
                return a.entry.Register < b.entry.Register;
            });
            return out;
        };
        chunks.push_back(WriteSignatureChunk("ISG1", names(metadata->input), true, nullptr));
        const auto output_names = names(metadata->output);
        chunks.push_back(WriteSignatureChunk("OSG1", output_names, false, nullptr));
        for (const auto& n : output_names) container->output.push_back(n.entry);
        if (!metadata->patchConstant.empty())
            chunks.push_back(WriteSignatureChunk("PSG1", names(metadata->patchConstant), type == 4, nullptr));
    }
    chunks.push_back(std::move(code));
    WriteContainer(chunks, container->bytes);

    container->programType = type;
    container->dxil = true;
    return {};
}

Result BuildLibraryContainer(const UINT* payload, size_t capacity, Container* container)
{
    return BuildStateObjectContainer(payload, capacity, container, nullptr);
}

Result BuildGenericContainer(const UINT* payload, size_t capacity, Container* container, dxil::Signatures* metadata)
{
    if (!metadata) return Fail(Status::InvalidArgument, "no generic program metadata output");
    return BuildStateObjectContainer(payload, capacity, container, metadata);
}

Result InputLayoutSemantic(const SignatureView& vertexInput, UINT inputRegister, Semantic* semantic)
{
    // Vertex inputs carry no stream and no pixel-output rule; validation of the full signature is the
    // container build's job, this only needs the entries to be present.
    if (vertexInput.count && !vertexInput.entries)
        return Fail(Status::InvalidArgument, "input entries missing");

    std::vector<Named> named = NameSignature(vertexInput.entries, vertexInput.count, false);
    const Named* best = nullptr;

    for (const Named& n : named)
    {
        if (n.entry.Register != inputRegister || n.entry.SystemValue != D3D10_SB_NAME_UNDEFINED)
            continue;
        if (!best || FirstComponent(n.entry.Mask) < FirstComponent(best->entry.Mask))
            best = &n;
    }

    if (!best)
        return Fail(Status::InvalidArgument, "no input signature entry on register " + std::to_string(inputRegister));

    semantic->name = best->name;
    semantic->index = best->index;
    return {};
}

Result StreamOutputSemantic(const Container& lastStage, const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY& entry,
        StreamOutputElement* element)
{
    *element = {};

    uint32_t mask = entry.RegisterMask & 0xfu;
    if (!mask || (entry.RegisterMask & ~0xfu) || entry.Stream > 3)
        return Fail(Status::InvalidArgument, "stream-output entry mask or stream out of range");

    uint32_t first = FirstComponent(mask);
    uint32_t count = ComponentCount(mask);
    if ((mask >> first) != (1u << count) - 1u)
        return Fail(Status::InvalidArgument, "stream-output entry mask not contiguous");

    element->componentCount = BYTE(count);

    // A hole: no semantic, skips its components in the buffer.
    if (entry.RegisterIndex == ~0u)
    {
        element->gap = true;
        return {};
    }

    bool isPixel = lastStage.programType == U(D3D10_SB_PIXEL_SHADER);
    bool hasStreams = lastStage.programType == U(D3D10_SB_GEOMETRY_SHADER);
    std::vector<Named> named = NameSignature(lastStage.output.data(), UINT(lastStage.output.size()), isPixel);

    for (const Named& n : named)
    {
        uint32_t entryMask = n.entry.Mask & 0xfu;
        if (n.entry.Register != entry.RegisterIndex || n.entry.Stream != (hasStreams ? entry.Stream : 0u)
                || !(entryMask & (1u << first)))
            continue;
        if (mask & ~entryMask)
            return Fail(Status::InvalidArgument, "stream-output entry spans more than one signature element");

        element->startComponent = BYTE(first - FirstComponent(entryMask));
        if (!lastStage.dxil)
        {
            element->semantic.name = n.name;
            element->semantic.index = n.index;
            return {};
        }
        return DxilOutputSemantic(lastStage, n.entry, &element->semantic);
    }

    return Fail(Status::InvalidArgument, "stream-output register " + std::to_string(entry.RegisterIndex)
            + " stream " + std::to_string(entry.Stream) + " not in the output signature");
}

}
