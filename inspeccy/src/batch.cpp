#include "batch.h"
#include "irq_report.h"
#include "span_report.h"
#include "io.h"
#include "json_parser.h"
#include "memory.h"
#include "z80.h"
#include <trace/sld.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <filesystem>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace
{
struct Scalar
{
	std::string Kind = "literal", Name, Type;
	int64_t Literal = 0, Add = 0;
	uint64_t Mask = UINT64_MAX;
	uint32_t Page = 0, Offset = 0, Length = 0;
};
struct Step
{
	std::string Op, Name, Path, Symbol, Type;
	std::string File, Mode = "completed", Compare = "eq";
	Scalar Left, Right;
	int EntryPage = -1;
	std::vector<std::pair<std::string, uint32_t>> Registers;
	std::vector<uint8_t> Bytes;
	uint64_t Cycles = 0;
	uint32_t Page = 0, Offset = 0, Length = 0, Index = 0, Value = 0, Pc = 0, ReturnPc = 0;
	bool Until = false;
	int UntilPage = -1;
	unsigned StackWords = 16, PcBytes = 16;
	DeviceQuery Device;
};
std::string Quote(const std::string& S)
{
	std::string R = "\"";
	const char* H = "0123456789abcdef";
	for (unsigned char C : S)
	{
		if (C == '"' || C == '\\')
		{
			R += '\\';
			R += char(C);
		}
		else if (C < 32)
		{
			R += "\\u00";
			R += H[C >> 4];
			R += H[C & 15];
		}
		else
		{
			R += char(C);
		}
	}
	return R + '"';
}
void Fields(const JsonValue& V, std::initializer_list<const char*> Allowed)
{
	if (!V.IsObject())
	{
		throw std::runtime_error("expected an object");
	}
	std::set<std::string> Seen;
	for (const auto& K : V.m_O)
	{
		if (!Seen.insert(K.first).second)
		{
			throw std::runtime_error("duplicate field: " + K.first);
		}
		if (std::none_of(Allowed.begin(), Allowed.end(),
				[&](const char* A)
				{
					return K.first == A;
				}))
		{
			throw std::runtime_error("unknown field: " + K.first);
		}
	}
}
const JsonValue& Required(const JsonValue& V, const char* Key)
{
	const auto* P = V.Find(Key);
	if (!P)
	{
		throw std::runtime_error(std::string("missing field: ") + Key);
	}
	return *P;
}
std::string String(const JsonValue& V, const char* Key)
{
	const auto& P = Required(V, Key);
	if (!P.IsString())
	{
		throw std::runtime_error(std::string("expected string: ") + Key);
	}
	return P.m_S;
}
struct Resolver
{
	const SldSymbolMap& Map;
	bool Bound;
	std::map<unsigned, unsigned> Slots;
	SldSymbolMap::Symbol Get(const std::string& Name) const
	{
		if (!Bound)
		{
			throw std::runtime_error("symbolic batches require --build-manifest (use --allow-build-mismatch REASON "
									 "only for intentional legacy/patch state)");
		}
		SldSymbolMap::Symbol S;
		std::string Error;
		if (!Map.Resolve(Name, S, Error))
		{
			throw std::runtime_error(Error);
		}
		return S;
	}
	SldSymbolMap::Symbol Memory(const std::string& Name) const
	{
		auto S = Get(Name);
		if (S.Value > 65535)
		{
			throw std::runtime_error("symbol is not a CPU address: " + Name);
		}
		if (S.Page < 0)
		{
			const auto I = Slots.find(S.Value / 8192);
			if (I == Slots.end())
			{
				throw std::runtime_error("unbanked symbol needs symbol_slots: " + Name);
			}
			S.Page = int(I->second);
		}
		return S;
	}
};
uint64_t Number(const JsonValue& V, uint64_t Max, const Resolver* Symbols = nullptr)
{
	uint64_t N = 0;
	uint32_t Hex = 0;
	if (V.IsObject() && Symbols)
	{
		Fields(V, {"symbol"});
		N = Symbols->Get(String(V, "symbol")).Value;
	}
	else if (V.IsString() && ParseHexQuoted(V.m_S, Hex))
	{
		N = Hex;
	}
	else if (!V.TryAsUInt(N))
	{
		throw std::runtime_error("expected unsigned integer or $hex string");
	}
	if (N > Max)
	{
		throw std::runtime_error("number out of range");
	}
	return N;
}
uint32_t Num(const JsonValue& V, const char* Key, uint32_t Max, const Resolver* Symbols = nullptr)
{
	return uint32_t(Number(Required(V, Key), Max, Symbols));
}
uint32_t Register(Z80State& C, const std::string& Name, bool Write = false, uint32_t Value = 0)
{
	struct ByteRegister
	{
		const char* Name;
		uint16_t* Pair;
		unsigned Shift;
	};
	const ByteRegister Bytes[] = {{"A", &C.AF, 8}, {"F", &C.AF, 0}, {"B", &C.BC, 8}, {"C", &C.BC, 0}, {"D", &C.DE, 8},
		{"E", &C.DE, 0}, {"H", &C.HL, 8}, {"L", &C.HL, 0}, {"A'", &C.AFp, 8}, {"F'", &C.AFp, 0}, {"B'", &C.BCp, 8},
		{"C'", &C.BCp, 0}, {"D'", &C.DEp, 8}, {"E'", &C.DEp, 0}, {"H'", &C.HLp, 8}, {"L'", &C.HLp, 0},
		{"IXH", &C.IX, 8}, {"IXL", &C.IX, 0}, {"IYH", &C.IY, 8}, {"IYL", &C.IY, 0}};
	for (const auto& B : Bytes)
	{
		if (Name != B.Name)
		{
			continue;
		}
		if (Value > 255)
		{
			throw std::runtime_error("register value out of range");
		}
		if (Write)
		{
			*B.Pair = uint16_t((*B.Pair & ~(255u << B.Shift)) | (Value << B.Shift));
		}
		return (*B.Pair >> B.Shift) & 255u;
	}
#define REG16(N, M)                                                                                                    \
	if (Name == N)                                                                                                     \
	{                                                                                                                  \
		if (Value > 65535)                                                                                             \
			throw std::runtime_error("register value out of range");                                                   \
		if (Write)                                                                                                     \
			C.M = uint16_t(Value);                                                                                     \
		return C.M;                                                                                                    \
	}
#define REG8(N, M, MAX)                                                                                                \
	if (Name == N)                                                                                                     \
	{                                                                                                                  \
		if (Value > MAX)                                                                                               \
			throw std::runtime_error("register value out of range");                                                   \
		if (Write)                                                                                                     \
			C.M = uint8_t(Value);                                                                                      \
		return C.M;                                                                                                    \
	}
	REG16("AF", AF)
	REG16("BC", BC)
	REG16("DE", DE)
	REG16("HL", HL) REG16("AF'", AFp) REG16("BC'", BCp) REG16("DE'", DEp) REG16("HL'", HLp) REG16("IX", IX)
		REG16("IY", IY) REG16("SP", SP) REG16("PC", PC) REG16("WZ", m_MemPtr) REG8("I", I, 255) REG8("R", R, 255)
			REG8("IFF1", IFF1, 1) REG8("IFF2", IFF2, 1) REG8("IM", IM, 2)
#undef REG16
#undef REG8
				if (Name == "HALTED" || Name == "EI_PENDING")
	{
		if (Value > 1)
		{
			throw std::runtime_error("boolean register value out of range");
		}
		bool& B = Name == "HALTED" ? C.m_bHalted : C.m_bEiPending;
		if (Write)
		{
			B = Value != 0;
		}
		return B;
	}
	throw std::runtime_error("unknown register: " + Name);
}
uint32_t ScalarLength(const std::string& Type)
{
	if (Type == "u8" || Type == "i8")
	{
		return 1;
	}
	if (Type == "u16le" || Type == "i16le")
	{
		return 2;
	}
	if (Type == "u32le" || Type == "i32le")
	{
		return 4;
	}
	throw std::runtime_error("scalar type must be u8/u16le/u32le or i8/i16le/i32le");
}
Scalar ParseScalar(const JsonValue& V, const IoContext& Io, const Resolver& Symbols)
{
	Scalar S;
	if (!V.IsObject())
	{
		if (!V.TryAsInt(S.Literal))
		{
			S.Literal = int64_t(Number(V, INT64_MAX));
		}
		return S;
	}
	Fields(V, {"register", "metric", "saved", "symbol", "page", "offset", "type", "mask", "add"});
	const bool Memory = V.Find("type") != nullptr;
	const unsigned Selectors = unsigned(V.Find("register") != nullptr) + unsigned(V.Find("metric") != nullptr) +
							   unsigned(V.Find("saved") != nullptr) + unsigned(Memory) +
							   unsigned(!Memory && V.Find("symbol"));
	if (Selectors != 1)
	{
		throw std::runtime_error("scalar needs exactly one source");
	}
	if (Memory)
	{
		S.Kind = "memory";
		S.Type = String(V, "type");
		S.Length = ScalarLength(S.Type);
		if (V.Find("symbol"))
		{
			if (V.Find("page"))
			{
				throw std::runtime_error("use symbol or page, not both");
			}
			const auto Location = Symbols.Memory(String(V, "symbol"));
			S.Page = uint32_t(Location.Page);
			S.Offset = Location.Value % 8192;
		}
		else
		{
			S.Page = Num(V, "page", uint32_t(Io.m_Mem.GetEffectiveRamPages() - 1), &Symbols);
		}
		S.Offset += V.Find("offset") ? Num(V, "offset", 8191) : 0;
		if (S.Page >= unsigned(Io.m_Mem.GetEffectiveRamPages()) || S.Offset > 8192 - S.Length)
		{
			throw std::runtime_error("scalar memory range crosses an 8K page or RAM limit");
		}
	}
	else
	{
		if (V.Find("page") || V.Find("offset"))
		{
			throw std::runtime_error("page/offset require a memory scalar type");
		}
		if (V.Find("symbol"))
		{
			S.Literal = Symbols.Get(String(V, "symbol")).Value;
		}
		else
		{
			S.Kind = V.Find("register") ? "register" : V.Find("metric") ? "metric" : "saved";
			S.Name = String(V, S.Kind.c_str());
			if (S.Name.empty() || S.Name.size() > 128)
			{
				throw std::runtime_error("scalar name must be 1..128 bytes");
			}
			if (S.Kind == "register")
			{
				Z80State Dummy;
				Register(Dummy, S.Name);
			}
			if (S.Kind == "metric" && S.Name != "cycles" && S.Name != "last_cycles" && S.Name != "wall_nanos" &&
				S.Name != "interrupts" && S.Name != "missed_interrupts")
			{
				throw std::runtime_error("unknown metric: " + S.Name);
			}
		}
	}
	if (V.Find("mask"))
	{
		S.Mask = Number(Required(V, "mask"), INT64_MAX);
	}
	if (const auto* Add = V.Find("add"); Add && !Add->TryAsInt(S.Add))
	{
		throw std::runtime_error("scalar add must be a signed integer");
	}
	return S;
}
int64_t ScalarValue(const Scalar& S, Z80State& Cpu, const IoContext& Io, uint64_t Start, uint64_t LastCycles,
	const std::map<std::string, int64_t>& Saved)
{
	int64_t V = S.Literal;
	if (S.Kind == "register")
	{
		V = Register(Cpu, S.Name);
	}
	else if (S.Kind == "saved")
	{
		V = Saved.at(S.Name);
	}
	else if (S.Kind == "metric")
	{
		const uint64_t N = S.Name == "cycles"		 ? Cpu.m_Cycles - Start
						   : S.Name == "last_cycles" ? LastCycles
						   : S.Name == "wall_nanos"	 ? Io.WallNanosNow(Cpu.m_Cycles)
						   : S.Name == "interrupts"	 ? Cpu.m_InterruptsAccepted
													 : Cpu.m_MissedInterrupts;
		if (N > INT64_MAX)
		{
			throw std::runtime_error("metric exceeds signed 64-bit range");
		}
		V = int64_t(N);
	}
	else if (S.Kind == "memory")
	{
		const uint8_t* P = Io.m_Mem.Ram16KBank(int(S.Page / 2)) + (S.Page % 2) * 8192 + S.Offset;
		uint64_t Raw = 0;
		for (uint32_t I = 0; I < S.Length; ++I)
		{
			Raw |= uint64_t(P[I]) << (I * 8);
		}
		V = int64_t(Raw);
		if (S.Type[0] == 'i' && (Raw & (uint64_t(1) << (S.Length * 8 - 1))))
		{
			V -= int64_t(1) << (S.Length * 8);
		}
	}
	if (S.Mask != UINT64_MAX)
	{
		V = int64_t(uint64_t(V) & S.Mask);
	}
	if ((S.Add > 0 && V > INT64_MAX - S.Add) || (S.Add < 0 && V < INT64_MIN - S.Add))
	{
		throw std::runtime_error("scalar addition overflows signed 64-bit range");
	}
	return V + S.Add;
}
bool CompareValues(int64_t Left, int64_t Right, const std::string& Compare)
{
	if (Compare == "eq")
	{
		return Left == Right;
	}
	if (Compare == "ne")
	{
		return Left != Right;
	}
	if (Compare == "lt")
	{
		return Left < Right;
	}
	if (Compare == "le")
	{
		return Left <= Right;
	}
	if (Compare == "gt")
	{
		return Left > Right;
	}
	return Left >= Right; // parser accepts ge as the remaining comparison
}
std::vector<uint8_t> Hex(const std::string& S)
{
	std::vector<uint8_t> B;
	int High = -1;
	for (unsigned char C : S)
	{
		if (std::isspace(C))
		{
			continue;
		}
		int V = C >= '0' && C <= '9'   ? C - '0'
				: C >= 'A' && C <= 'F' ? C - 'A' + 10
				: C >= 'a' && C <= 'f' ? C - 'a' + 10
									   : -1;
		if (V < 0)
		{
			throw std::runtime_error("invalid hex byte string");
		}
		if (High < 0)
		{
			High = V;
		}
		else
		{
			B.push_back(uint8_t(High * 16 + V));
			High = -1;
		}
	}
	if (High >= 0 || B.empty())
	{
		throw std::runtime_error("hex needs complete byte pairs");
	}
	return B;
}
void ParseSteps(
	const JsonValue& List, std::vector<Step>& Out, const IoContext& Io, const Resolver& Symbols, unsigned Depth = 0)
{
	const auto& Mem = Io.m_Mem;
	if (!List.IsArray() || Depth > 8)
	{
		throw std::runtime_error("steps must be an array; maximum repeat depth is eight");
	}
	uint64_t ExpandedBytes = 0;
	auto Size = [](const Step& S)
	{
		return sizeof(Step) + S.Name.size() + S.Path.size() + S.Symbol.size() + S.Type.size() + S.Bytes.size() +
			   S.File.size() + S.Left.Name.size() + S.Right.Name.size() + S.Registers.size() * 64 +
			   S.Device.Expected.size() * 2;
	};
	size_t SourceIndex = 0;
	for (const auto& V : List.m_A)
	{
		Step S;
		S.Path = "steps[" + std::to_string(SourceIndex++) + "]";
		S.Op = String(V, "op");
		if (V.Find("name"))
		{
			S.Name = String(V, "name");
		}
		if (S.Name.size() > 128)
		{
			throw std::runtime_error("step name exceeds 128 UTF-8 bytes");
		}
		if (S.Op == "repeat")
		{
			Fields(V, {"op", "name", "count", "steps"});
			uint32_t Count = Num(V, "count", 100000);
			if (!Count)
			{
				throw std::runtime_error("repeat count must be positive");
			}
			std::vector<Step> Body;
			ParseSteps(Required(V, "steps"), Body, Io, Symbols, Depth + 1);
			if (Body.empty() || Body.size() * Count + Out.size() > 100000)
			{
				throw std::runtime_error("batch exceeds 100000 expanded steps, or repeat is empty");
			}
			for (const auto& B : Body)
			{
				ExpandedBytes += Size(B) * Count;
			}
			if (ExpandedBytes > 32 * 1024 * 1024)
			{
				throw std::runtime_error("expanded batch exceeds 32 MiB");
			}
			for (uint32_t I = 0; I < Count; ++I)
			{
				for (auto B : Body)
				{
					B.Path = S.Path + ".repeat[" + std::to_string(I) + "]." + B.Path;
					Out.push_back(std::move(B));
				}
			}
			continue;
		}
		if (S.Op == "set" || S.Op == "expect_regs")
		{
			Fields(V, {"op", "name", "registers"});
			const auto& R = Required(V, "registers");
			if (!R.IsObject() || R.m_O.empty())
			{
				throw std::runtime_error("registers must be a nonempty object");
			}
			Z80State Dummy;
			std::set<std::string> Seen;
			for (const auto& K : R.m_O)
			{
				uint32_t N = uint32_t(Number(K.second, 65535, &Symbols));
				if (!Seen.insert(K.first).second)
				{
					throw std::runtime_error("duplicate register: " + K.first);
				}
				Register(Dummy, K.first, true, N);
				S.Registers.push_back({K.first, N});
			}
		}
		else if (S.Op == "write" || S.Op == "fill" || S.Op == "expect_memory" || S.Op == "read" ||
				 S.Op == "write_value" || S.Op == "expect_value" || S.Op == "read_value")
		{
			const bool Typed = S.Op.find("_value") != std::string::npos;
			const bool Read = S.Op == "read" || S.Op == "read_value";
			if (S.Op == "fill")
			{
				Fields(V, {"op", "name", "symbol", "page", "offset", "length", "value"});
			}
			else if (Typed && Read)
			{
				Fields(V, {"op", "name", "symbol", "page", "offset", "type"});
			}
			else if (Typed)
			{
				Fields(V, {"op", "name", "symbol", "page", "offset", "type", "value"});
			}
			else if (Read)
			{
				Fields(V, {"op", "name", "symbol", "page", "offset", "length"});
			}
			else
			{
				Fields(V, {"op", "name", "symbol", "page", "offset", "hex"});
			}
			if (V.Find("symbol"))
			{
				if (V.Find("page"))
				{
					throw std::runtime_error("use symbol or page, not both");
				}
				S.Symbol = String(V, "symbol");
				const auto Sym = Symbols.Memory(S.Symbol);
				if (Sym.Page < 0)
				{
					throw std::runtime_error("memory symbol has no physical page: " + S.Symbol);
				}
				S.Page = uint32_t(Sym.Page);
				S.Offset = (Sym.Value % 8192) + (V.Find("offset") ? Num(V, "offset", 8191) : 0);
			}
			else
			{
				S.Page = Num(V, "page", uint32_t(Mem.GetEffectiveRamPages() - 1), &Symbols);
				S.Offset = Num(V, "offset", 8191);
			}
			if (S.Page >= uint32_t(Mem.GetEffectiveRamPages()) || S.Offset >= 8192)
			{
				throw std::runtime_error("symbol outside physical RAM page");
			}
			if (S.Op == "fill")
			{
				S.Length = Num(V, "length", 8192);
				S.Value = Num(V, "value", 255, &Symbols);
			}
			else if (Typed)
			{
				S.Type = String(V, "type");
				S.Length = S.Type == "u8" ? 1 : S.Type == "u16le" ? 2 : S.Type == "u32le" ? 4 : 0;
				if (!S.Length)
				{
					throw std::runtime_error("type must be u8, u16le or u32le");
				}
				if (!Read)
				{
					S.Value = uint32_t(Number(
						Required(V, "value"), S.Length == 4 ? UINT32_MAX : (1u << (8 * S.Length)) - 1, &Symbols));
					for (uint32_t I = 0; I < S.Length; ++I)
					{
						S.Bytes.push_back(uint8_t(S.Value >> (8 * I)));
					}
				}
			}
			else if (Read)
			{
				S.Length = Num(V, "length", 8192);
			}
			else
			{
				S.Bytes = Hex(String(V, "hex"));
				S.Length = uint32_t(S.Bytes.size());
			}
			if (!S.Length || S.Length > 8192 - S.Offset)
			{
				throw std::runtime_error("memory range crosses an 8K page");
			}
		}
		else if (S.Op == "nextreg")
		{
			Fields(V, {"op", "name", "index", "value"});
			if (!Mem.IsNext())
			{
				throw std::runtime_error("nextreg requires a Next machine");
			}
			S.Index = Num(V, "index", 255);
			S.Value = Num(V, "value", 255, &Symbols);
		}
		else if (S.Op == "run" || S.Op == "call")
		{
			if (S.Op == "call")
			{
				Fields(V, {"op", "name", "pc", "symbol", "return_pc", "cycles"});
			}
			else
			{
				Fields(V, {"op", "name", "cycles", "until_pc", "until_page"});
			}
			S.Cycles = Number(Required(V, "cycles"), UINT64_MAX);
			if (!S.Cycles)
			{
				throw std::runtime_error("cycles must be positive");
			}
			if (S.Op == "call")
			{
				if (V.Find("symbol"))
				{
					if (V.Find("pc"))
					{
						throw std::runtime_error("use symbol or pc, not both");
					}
					S.Symbol = String(V, "symbol");
					const auto Sym = Symbols.Memory(S.Symbol);
					if (Sym.Page < 0 || Sym.Value > 65535)
					{
						throw std::runtime_error("call symbol must have a physical address");
					}
					S.Pc = Sym.Value;
					S.EntryPage = Sym.Page;
				}
				else
				{
					S.Pc = Num(V, "pc", 65535);
				}
				S.ReturnPc = Num(V, "return_pc", 65535);
				S.Until = true;
				if (S.Pc == S.ReturnPc)
				{
					throw std::runtime_error("call entry and return PC must differ");
				}
			}
			else if (V.Find("until_pc"))
			{
				S.ReturnPc = Num(V, "until_pc", 65535);
				S.Until = true;
			}
			if (V.Find("until_page"))
			{
				if (!S.Until || !Mem.IsNext())
				{
					throw std::runtime_error("until_page requires until_pc and a Next machine");
				}
				S.UntilPage = int(Num(V, "until_page", uint32_t(Mem.GetEffectiveRamPages() - 1)));
			}
		}
		else if (S.Op == "capture" || S.Op == "checkpoint")
		{
			if (S.Op == "capture")
			{
				Fields(V, {"op", "name", "path", "mode"});
			}
			else
			{
				Fields(V, {"op", "name", "path"});
			}
			S.File = String(V, "path");
			if (S.File.empty() || S.File.size() > 4096 || S.File.find('\0') != std::string::npos)
			{
				throw std::runtime_error("artifact path must be 1..4096 bytes without nulls");
			}
			if (V.Find("mode"))
			{
				S.Mode = String(V, "mode");
			}
			if (S.Mode != "completed" && S.Mode != "current" && S.Mode != "layers")
			{
				throw std::runtime_error("capture mode must be completed, current or layers");
			}
		}
		else if (S.Op == "let" || S.Op == "expect")
		{
			if (S.Op == "let")
			{
				Fields(V, {"op", "name", "value"});
				if (S.Name.empty())
				{
					throw std::runtime_error("let requires a name");
				}
				S.Left = ParseScalar(Required(V, "value"), Io, Symbols);
			}
			else
			{
				Fields(V, {"op", "name", "left", "compare", "right"});
				S.Left = ParseScalar(Required(V, "left"), Io, Symbols);
				S.Right = ParseScalar(Required(V, "right"), Io, Symbols);
				if (V.Find("compare"))
				{
					S.Compare = String(V, "compare");
				}
				if (S.Compare != "eq" && S.Compare != "ne" && S.Compare != "lt" && S.Compare != "le" &&
					S.Compare != "gt" && S.Compare != "ge")
				{
					throw std::runtime_error("comparison must be eq/ne/lt/le/gt/ge");
				}
			}
		}
		else if (S.Op == "read_regs")
		{
			Fields(V, {"op", "name"});
		}
		else if (S.Op == "read_state")
		{
			Fields(V, {"op", "name", "stack_words", "pc_bytes"});
			if (V.Find("stack_words"))
			{
				S.StackWords = Num(V, "stack_words", 64);
			}
			if (V.Find("pc_bytes"))
			{
				S.PcBytes = Num(V, "pc_bytes", 64);
			}
		}
		else if (S.Op == "read_device" || S.Op == "expect_device")
		{
			S.Device = ParseDeviceQuery(V, Io, S.Op == "expect_device");
		}
		else
		{
			throw std::runtime_error("unknown operation: " + S.Op);
		}
		if (Out.size() >= 100000)
		{
			throw std::runtime_error("batch exceeds 100000 expanded steps");
		}
		ExpandedBytes += Size(S);
		if (ExpandedBytes > 32 * 1024 * 1024)
		{
			throw std::runtime_error("expanded batch exceeds 32 MiB");
		}
		Out.push_back(std::move(S));
	}
}
std::string BytesJson(const uint8_t* B, uint32_t N)
{
	const char* H = "0123456789ABCDEF";
	std::string R = "\"";
	for (uint32_t I = 0; I < N; ++I)
	{
		R += H[B[I] >> 4];
		R += H[B[I] & 15];
	}
	return R + '"';
}
} // namespace

int RunBatch(const std::string& Path, const std::string& ReportPath, Z80State& Cpu, IoContext& Io, uint64_t& Budget,
	TraceWriter* Trace, RunSummary& Summary, const SldSymbolMap& Symbols, bool BoundSymbols,
	const InspectionIdentity& Identity, const BatchArtifacts& Artifacts)
{
	const uint64_t Start = Cpu.m_Cycles;
	std::vector<Step> Steps;
	std::string Error, Observations, FailureDetails;
	size_t Completed = 0;
	int Exit = 0;
	try
	{
		std::ifstream F(Path, std::ios::binary);
		if (!F)
		{
			Exit = 3;
			throw std::runtime_error("cannot open batch: " + Path);
		}
		F.seekg(0, std::ios::end);
		if (F.tellg() > 4 * 1024 * 1024)
		{
			throw std::runtime_error("batch file exceeds 4 MiB");
		}
		F.seekg(0);
		std::string Text((std::istreambuf_iterator<char>(F)), {});
		JsonValue Root;
		std::string ParseError;
		if (!ParseJson(Text, Root, ParseError))
		{
			throw std::runtime_error(ParseError);
		}
		Fields(Root, {"version", "steps", "symbol_slots"});
		if (Num(Root, "version", 1) != 1)
		{
			throw std::runtime_error("batch version must be 1");
		}
		Resolver Resolve{Symbols, BoundSymbols, {}};
		if (const auto* Slots = Root.Find("symbol_slots"))
		{
			if (!Slots->IsObject())
			{
				throw std::runtime_error("symbol_slots must map CPU slots 0..7 to physical 8K pages");
			}
			for (const auto& Entry : Slots->m_O)
			{
				if (Entry.first.size() != 1 || Entry.first[0] < '0' || Entry.first[0] > '7' ||
					!Resolve.Slots
						.emplace(unsigned(Entry.first[0] - '0'),
							unsigned(Number(Entry.second, Io.m_Mem.GetEffectiveRamPages() - 1)))
						.second)
				{
					throw std::runtime_error("invalid or duplicate symbol_slots entry");
				}
			}
		}
		ParseSteps(Required(Root, "steps"), Steps, Io, Resolve);
		if (Steps.empty())
		{
			throw std::runtime_error("batch is empty");
		}
		OutputPaths Paths = Artifacts.Paths;
		if (Paths.m_Files.empty())
		{
			Paths.AddInput(Path);
			Paths.AddOutput(ReportPath);
		}
		std::set<std::string> SavedNames;
		bool HaveRun = false;
		unsigned ArtifactCount = 0;
		uint64_t OutputBytes = 1024 * 1024; // leave room for bounded failure context
		for (auto& S : Steps)
		{
			if (S.Op == "let" || S.Op == "expect")
			{
				for (const Scalar* Value : {&S.Left, &S.Right})
				{
					if (Value->Kind == "saved" && !SavedNames.count(Value->Name))
					{
						throw std::runtime_error("saved scalar has no preceding let: " + Value->Name);
					}
					if (Value->Kind == "metric" && Value->Name == "last_cycles" && !HaveRun)
					{
						throw std::runtime_error("last_cycles requires a preceding run or call");
					}
				}
				if (S.Op == "let")
				{
					SavedNames.insert(S.Name);
				}
			}
			if (S.Op == "run" || S.Op == "call")
			{
				HaveRun = true;
			}
			if (S.Op == "capture" || S.Op == "checkpoint")
			{
				if (++ArtifactCount > 256)
				{
					throw std::runtime_error("batch exceeds 256 artifacts");
				}
				if (S.Op == "capture" && !Artifacts.Capture)
				{
					throw std::runtime_error("capture writer unavailable");
				}
				if (S.Op == "capture" && S.Mode == "completed" && !Io.m_Mem.IsPixelAccurate())
				{
					throw std::runtime_error(
						"completed capture requires --pixel-accurate; use mode current for a still");
				}
				if (S.Op == "checkpoint" && !Artifacts.Checkpoint)
				{
					throw std::runtime_error("checkpoint writer unavailable");
				}
				const std::string Index = std::to_string(&S - Steps.data());
				for (size_t At; (At = S.File.find("{step}")) != std::string::npos;)
				{
					S.File.replace(At, 6, Index);
				}
				if (S.File.find_first_of("{}") != std::string::npos)
				{
					throw std::runtime_error("artifact path only supports {step}");
				}
				S.File = std::filesystem::absolute(std::filesystem::path(Path).parent_path() / S.File)
							 .lexically_normal()
							 .string();
				Paths.AddOutput(S.File);
				OutputBytes += 6 * S.File.size() + 512;
			}
			if (S.Op == "let")
			{
				OutputBytes += 1024;
			}
			OutputBytes += (S.Op == "read" || S.Op == "read_value") ? 2 * S.Length + 256
						   : S.Op == "read_regs"					? 768
						   : S.Op == "read_state"
							   ? 4096ull + 6 * Identity.Override.size() + (2 * S.StackWords + S.PcBytes + 1) * 4096ull
						   : S.Op == "read_device" ? 8192
												   : 0;
			if (OutputBytes > 16 * 1024 * 1024)
			{
				throw std::runtime_error("requested observations exceed 16 MiB");
			}
		}
		std::string PathError;
		if (!Paths.Validate(PathError))
		{
			throw std::runtime_error(PathError);
		}
	}
	catch (const std::exception& E)
	{
		if (!Exit)
		{
			Exit = 4;
		}
		Error = E.what();
	}
	if (!Exit)
	{
		Io.m_bBudgetInCycles = true;
		std::map<std::string, int64_t> Saved;
		uint64_t LastCycles = 0;
		try
		{
			for (const Step& S : Steps)
			{
				if (Io.m_IrqDiagnostics)
				{
					Io.m_IrqDiagnostics->BatchStep = int64_t(Completed);
				}
				std::string Observation;
				if (S.Op == "set" || S.Op == "expect_regs")
				{
					for (const auto& K : S.Registers)
					{
						uint32_t Got = Register(Cpu, K.first, S.Op == "set", K.second);
						if (S.Op == "expect_regs" && Got != K.second)
						{
							throw std::runtime_error(
								K.first + ": expected " + std::to_string(K.second) + ", got " + std::to_string(Got));
						}
					}
				}
				else if (S.Op == "nextreg")
				{
					Io.m_Mem.WriteNextReg(uint8_t(S.Index), uint8_t(S.Value), Cpu.PC, Cpu.m_Cycles);
				}
				else if (S.Op == "write" || S.Op == "fill" || S.Op == "expect_memory" || S.Op == "read" ||
						 S.Op == "write_value" || S.Op == "expect_value" || S.Op == "read_value")
				{
					uint8_t* P = Io.m_Mem.Ram16KBank(int(S.Page / 2)) + (S.Page % 2) * 8192 + S.Offset;
					if (S.Op == "fill" || S.Op == "write" || S.Op == "write_value")
					{
						// Preserve completed frames when host edits alter display RAM.
						// These remain debugger patches: no guest cycles or watchpoints.
						Io.m_Mem.FireBeamBoundary(Cpu.m_Cycles);
						if (Io.m_Mem.IsRasterTimelineEnabled() && (S.Page / 2 == 5 || S.Page / 2 == 7))
						{
							for (uint32_t I = 0; I < S.Length; ++I)
							{
								const uint8_t Value = S.Op == "fill" ? uint8_t(S.Value) : S.Bytes[I];
								if (P[I] != Value)
								{
									Io.m_Mem.NoteScreenEvent(Cpu.m_Cycles, MemoryBus::kScreenEventWrite,
										uint8_t(S.Page / 2), uint16_t((S.Page % 2) * 8192 + S.Offset + I), P[I], Value,
										0);
								}
							}
						}
					}
					if (S.Op == "fill")
					{
						std::fill_n(P, S.Length, uint8_t(S.Value));
					}
					else if (S.Op == "write" || S.Op == "write_value")
					{
						std::copy(S.Bytes.begin(), S.Bytes.end(), P);
					}
					else if (S.Op == "read" || S.Op == "read_value")
					{
						Observation = "\"hex\":" + BytesJson(P, S.Length);
						if (S.Op == "read_value")
						{
							uint32_t Value = 0;
							for (uint32_t I = 0; I < S.Length; ++I)
							{
								Value |= uint32_t(P[I]) << (I * 8);
							}
							Observation += ",\"value\":" + std::to_string(Value) + ",\"type\":" + Quote(S.Type);
						}
					}
					else if (!std::equal(S.Bytes.begin(), S.Bytes.end(), P))
					{
						uint32_t At = 0;
						while (At < S.Length && S.Bytes[At] == P[At])
						{
							++At;
						}
						uint32_t Count = std::min(32u, S.Length - At);
						FailureDetails = ",\"mismatch_offset\":" + std::to_string(S.Offset + At) +
										 ",\"expected_hex\":" + BytesJson(S.Bytes.data() + At, Count) +
										 ",\"actual_hex\":" + BytesJson(P + At, Count);
						throw std::runtime_error("memory mismatch at page " + std::to_string(S.Page) + " offset " +
												 std::to_string(S.Offset));
					}
				}
				else if (S.Op == "let" || S.Op == "expect")
				{
					const int64_t Left = ScalarValue(S.Left, Cpu, Io, Start, LastCycles, Saved);
					if (S.Op == "let")
					{
						Saved[S.Name] = Left;
						Observation = "\"value\":" + std::to_string(Left);
					}
					else
					{
						const int64_t Right = ScalarValue(S.Right, Cpu, Io, Start, LastCycles, Saved);
						if (!CompareValues(Left, Right, S.Compare))
						{
							FailureDetails = ",\"comparison\":" + Quote(S.Compare) +
											 ",\"actual\":" + std::to_string(Left) +
											 ",\"expected\":" + std::to_string(Right);
							throw std::runtime_error(
								"expected " + std::to_string(Left) + " " + S.Compare + " " + std::to_string(Right));
						}
					}
				}
				else if (S.Op == "capture" || S.Op == "checkpoint")
				{
					std::error_code Ec;
					std::filesystem::create_directories(std::filesystem::path(S.File).parent_path(), Ec);
					std::string Why = Ec.message();
					if (Ec || !(S.Op == "capture" ? Artifacts.Capture(S.File, S.Mode, Why)
												  : Artifacts.Checkpoint(S.File, Why)))
					{
						Exit = 3;
						throw std::runtime_error(S.Op + ": " + Why);
					}
					Observation = "\"artifact\":{\"kind\":" + Quote(S.Op) + ",\"path\":" + Quote(S.File) +
								  (S.Op == "capture" ? ",\"mode\":" + Quote(S.Mode) : "") + '}';
				}
				else if (S.Op == "read_regs")
				{
					Observation = "\"cpu\":" + InspectionCpuJson(Cpu);
				}
				else if (S.Op == "read_state")
				{
					Observation = "\"state\":" + InspectionStateJson(
													 Cpu, Io, Symbols, BoundSymbols, Identity, S.StackWords, S.PcBytes);
				}
				else if (S.Op == "read_device" || S.Op == "expect_device")
				{
					const auto Values = InspectDevice(S.Device, Io);
					if (S.Op == "read_device")
					{
						Observation = "\"device_state\":" + DeviceResultJson(S.Device, Io, Values);
					}
					else if (Values != S.Device.Expected)
					{
						size_t At = 0;
						while (Values[At] == S.Device.Expected[At])
						{
							++At;
						}
						FailureDetails = ",\"device_mismatch\":{" + DeviceSelectorJson(S.Device) +
										 ",\"relative_index\":" + std::to_string(At) +
										 ",\"unit\":" + Quote(S.Device.Raw ? "byte" : "entry") +
										 ",\"expected\":" + std::to_string(S.Device.Expected[At]) +
										 ",\"actual\":" + std::to_string(Values[At]) + '}';
						throw std::runtime_error("device mismatch: " + S.Device.Device);
					}
				}
				else if (S.Op == "run" || S.Op == "call")
				{
					if (S.Cycles > UINT64_MAX - Cpu.m_Cycles)
					{
						throw std::runtime_error("cycle budget overflows clock");
					}
					if (S.Op == "call")
					{
						if (Cpu.SP < 2 || Cpu.m_bHalted)
						{
							throw std::runtime_error("call needs a non-wrapping stack and a non-halted CPU");
						}
						const auto Entry = Io.m_Mem.Page8KAt(uint16_t(S.Pc));
						if (S.EntryPage >= 0 && (Entry.m_bIsRom || Entry.m_Index != S.EntryPage))
						{
							throw std::runtime_error("call target page is not mapped: " + S.Symbol);
						}
						// Match CALL's stack layout, without injecting any guest code.
						Cpu.SP -= 2;
						Io.m_Mem.Wr(Cpu.SP, uint8_t(S.ReturnPc));
						Io.m_Mem.Wr(uint16_t(Cpu.SP + 1), uint8_t(S.ReturnPc >> 8));
						if (Io.m_Mem.Rd(Cpu.SP) != uint8_t(S.ReturnPc) ||
							Io.m_Mem.Rd(uint16_t(Cpu.SP + 1)) != uint8_t(S.ReturnPc >> 8))
						{
							throw std::runtime_error("call stack is not writable");
						}
						Cpu.PC = uint16_t(S.Pc);
					}
					Io.m_bUntilPc = S.Until;
					Io.m_UntilPc = uint16_t(S.ReturnPc);
					Io.m_UntilPcPage = S.UntilPage;
					Budget = Cpu.m_Cycles + S.Cycles;
					const uint64_t Before = Cpu.m_Cycles;
					RunSummary Part = RunUntil(Cpu, Io, Budget, Trace);
					LastCycles = Cpu.m_Cycles - Before;
					Summary = Part;
					const RunResult Expected =
						S.Until ? RunResult::kRunResultReachedPc : RunResult::kRunResultBudgetReached;
					if (Part.m_Result != Expected)
					{
						throw std::runtime_error(S.Until ? "run did not reach the requested PC (budget or CPU stop)"
														 : "CPU stopped before the cycle budget");
					}
				}
				if (!Observation.empty())
				{
					if (!Observations.empty())
					{
						Observations += ',';
					}
					Observations += "{\"step\":" + std::to_string(Completed) + ",\"name\":" + Quote(S.Name) +
									",\"cycles\":" + std::to_string(Cpu.m_Cycles - Start) + "," + Observation + "}";
				}
				++Completed;
			}
		}
		catch (const std::exception& E)
		{
			if (!Exit)
			{
				Exit = 9;
			}
			Error = E.what();
		}
	}
	Summary.m_CyclesExecuted = Cpu.m_Cycles; // RunSummary uses the absolute CPU counter
	if (Io.m_IrqDiagnostics)
	{
		Io.m_IrqDiagnostics->BatchStep = -1;
	}
	Summary.m_LastPC = Cpu.PC;
	std::string Report = "{\"version\":1,\"ok\":" + std::string(Exit ? "false" : "true") +
						 ",\"completed_steps\":" + std::to_string(Completed) +
						 ",\"cycles\":" + std::to_string(Cpu.m_Cycles - Start) + ",\"observations\":[" + Observations +
						 "]";
	if (Io.m_IrqDiagnostics)
	{
		Report += ",\"irq_diagnostics\":" + IrqSummaryJson(*Io.m_IrqDiagnostics);
	}
	if (Io.m_SpanStats)
	{
		Report += ",\"span_stats\":" + SpanSummaryJson(*Io.m_SpanStats);
	}
	if (Exit)
	{
		Report += ",\"error\":" + Quote(Error) + ",\"failed_step\":" + std::to_string(Completed);
		if ((Exit == 9 || Exit == 3) && Completed < Steps.size())
		{
			const auto& S = Steps[Completed];
			Report += ",\"failure\":{\"name\":" + Quote(S.Name) + ",\"path\":" + Quote(S.Path) +
					  ",\"symbol\":" + Quote(S.Symbol) + ",\"page\":" + std::to_string(S.Page) +
					  ",\"offset\":" + std::to_string(S.Offset) + ",\"cpu\":" + InspectionCpuJson(Cpu) +
					  FailureDetails +
					  ",\"state\":" + InspectionStateJson(Cpu, Io, Symbols, BoundSymbols, Identity, 8, 8);
			if (Io.m_Mem.IsNext())
			{
				Report += ",\"mmu\":[";
				for (uint8_t I = 0; I < 8; ++I)
				{
					Report += (I ? "," : "") + std::to_string(Io.m_Mem.GetNextReg(0x50 + I));
				}
				Report += ']';
			}
			Report += '}';
		}
	}
	Report += "}\n";
	std::ofstream F(ReportPath, std::ios::binary);
	F << Report;
	F.close();
	if (!F)
	{
		fprintf(stderr, "cannot write batch report: %s\n", ReportPath.c_str());
		return 3;
	}
	fprintf(stderr, "batch: %zu steps, %llu cycles, %s%s\n", Completed,
		static_cast<unsigned long long>(Cpu.m_Cycles - Start), Exit ? "FAILED: " : "ok", Error.c_str());
	return Exit;
}
