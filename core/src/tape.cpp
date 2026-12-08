#include "tape.h"

#include "memory.h"
#include "z80.h"

#include <stdio.h>
#include <algorithm>
#include <vector>

bool TapePlayer::Load(const char* Path, std::string& OutError)
{
	FILE* F = fopen(Path, "rb");
	if (F == nullptr)
	{
		OutError = std::string("cannot open .tap: ") + Path;
		return false;
	}
	fseek(F, 0, SEEK_END);
	const long Size = ftell(F);
	fseek(F, 0, SEEK_SET);
	if (Size < 0)
	{
		fclose(F);
		OutError = "ftell failed";
		return false;
	}
	const size_t Sz = size_t(Size);
	std::vector<uint8_t> D(Sz);
	const size_t Got = fread(D.data(), 1, Sz, F);
	fclose(F);
	if (Got != size_t(Size))
	{
		OutError = "short read";
		return false;
	}

	m_Blocks.clear();
	m_Cursor = 0;
	m_Edges.reset();
	m_bMotorStarted = false;
	size_t IdxI = 0;
	while (IdxI + 2 <= D.size())
	{
		const size_t Len = size_t(D[IdxI]) | (size_t(D[IdxI + 1]) << 8);
		IdxI += 2;
		if (Len == 0)
		{
			continue; // empty block - skip
		}
		if (IdxI + Len > D.size())
		{
			OutError = "truncated .tap block";
			return false;
		}
		m_Blocks.emplace_back(D.begin() + long(IdxI), D.begin() + long(IdxI + Len));
		IdxI += Len;
	}
	if (m_Blocks.empty())
	{
		OutError = "no blocks in .tap";
		return false;
	}
	if (m_bPulseMode)
	{
		BuildEdges();
	}
	return true;
}

void TapePlayer::HandleLdBytes(Z80State& InOutCpu, MemoryBus& InOutMem, uint16_t RequestAF, bool bCheckFlag)
{
	// Simulate LD-BYTES return: pop the caller's return address into PC, then
	// set the carry flag to the load result. Do this up front so every path
	// (including the error paths) returns from the trapped call.
	const uint16_t Ret = uint16_t(InOutMem.Rd(InOutCpu.SP) | (InOutMem.Rd(uint16_t(InOutCpu.SP + 1)) << 8));
	InOutCpu.SP = uint16_t(InOutCpu.SP + 2);
	InOutCpu.PC = Ret;

	auto SetCarry = [&](bool bOk)
	{
		uint8_t Fl = InOutCpu.F();
		if (bOk)
		{
			Fl |= kFlagC;
		}
		else
		{
			Fl = uint8_t(Fl & ~kFlagC);
		}
		InOutCpu.SetF(Fl);
	};

	if (m_Cursor >= m_Blocks.size())
	{
		SetCarry(false); // tape exhausted -> loading error
		return;
	}

	const std::vector<uint8_t>& Blk = m_Blocks[m_Cursor++];
	if (Blk.size() < 2 || (bCheckFlag && Blk.front() != uint8_t(RequestAF >> 8)))
	{
		SetCarry(false);
		return;
	}

	const bool bLoad = (RequestAF & kFlagC) != 0;
	size_t Pos = bCheckFlag ? 1 : 0;
	uint8_t Parity = bCheckFlag ? Blk.front() : 0;
	while (InOutCpu.DE && Pos < Blk.size() - 1)
	{
		const uint8_t Byte = Blk[Pos++];
		if (bLoad)
		{
			InOutMem.Wr(InOutCpu.IX, Byte);
		}
		else if (InOutMem.Rd(InOutCpu.IX) != Byte)
		{
			SetCarry(false);
			return;
		}
		Parity ^= Byte;
		++InOutCpu.IX;
		--InOutCpu.DE;
		++m_BytesDelivered;
	}

	++m_BlocksDelivered;
	SetCarry(InOutCpu.DE == 0 && Parity == Blk[Pos]);
}

// ---- pulse mode ----

namespace
{
// The ROM loader's timings in T-states at 3.5 MHz (the SAVE routine's own
// constants, also the .tzx "standard speed data block" definition): one edge
// per pilot pulse, two sync pulses, two pulses per bit. A .tap carries no
// pause, so the customary second of silence follows each block.
const uint64_t kPilotT = 2168;
const uint64_t kPilotPulsesHeader = 8063; // flag byte < $80
const uint64_t kPilotPulsesData = 3223;
const uint64_t kSync1T = 667;
const uint64_t kSync2T = 735;
const uint64_t kBit0T = 855;
const uint64_t kBit1T = 1710;
const uint64_t kSettleT = 3500; // 1 ms: the line is brought low before the pause
const uint64_t kPauseT = 3'500'000; // 1 s

uint64_t TStatesToNanos(uint64_t T)
{
	return T * 2000 / 7; // one T-state at 3.5 MHz = 285.714... ns
}
} // namespace

void TapePlayer::SetPulseMode(bool bOn)
{
	m_bPulseMode = bOn;
	if (bOn && !m_Blocks.empty() && !m_Edges)
	{
		BuildEdges();
	}
}

void TapePlayer::BuildEdges()
{
	// Each edge is the START of a pulse: the level toggles there and holds
	// for the pulse length. The first edge is at motor start.
	size_t Total = 0;
	for (const std::vector<uint8_t>& Blk : m_Blocks)
	{
		Total += size_t(kPilotPulsesHeader) + 2 + Blk.size() * 16 + 1;
	}
	std::vector<uint64_t> Edges;
	Edges.reserve(Total);
	uint64_t T = 0;
	auto Pulse = [&](uint64_t Len)
	{
		Edges.push_back(TStatesToNanos(T));
		T += Len;
	};
	for (const std::vector<uint8_t>& Blk : m_Blocks)
	{
		const uint64_t Pilot = (Blk[0] & 0x80) ? kPilotPulsesData : kPilotPulsesHeader;
		for (uint64_t K = 0; K < Pilot; ++K)
		{
			Pulse(kPilotT);
		}
		Pulse(kSync1T);
		Pulse(kSync2T);
		for (const uint8_t B : Blk)
		{
			for (int Bit = 7; Bit >= 0; --Bit)
			{
				const uint64_t Len = ((B >> Bit) & 1) ? kBit1T : kBit0T;
				Pulse(Len);
				Pulse(Len);
			}
		}
		if (Edges.size() & 1)
		{
			Pulse(kSettleT); // odd count = the line is high: drop it for the pause
		}
		T += kPauseT;
	}
	m_Edges = std::make_shared<const std::vector<uint64_t>>(std::move(Edges));
}

uint8_t TapePlayer::EarBit(uint64_t Cycle, uint64_t NowNanos)
{
	if (!m_bMotorStarted)
	{
		if (Cycle < m_MotorArmCycle)
		{
			return 0;
		}
		m_bMotorStarted = true;
		m_MotorStartNanos = NowNanos;
	}
	if (!m_Edges || NowNanos < m_MotorStartNanos)
	{
		return 0;
	}
	// The level is the parity of the edges passed so far.
	const std::vector<uint64_t>& E = *m_Edges;
	const uint64_t Pos = NowNanos - m_MotorStartNanos;
	const size_t Passed = size_t(std::upper_bound(E.begin(), E.end(), Pos) - E.begin());
	return (Passed & 1) ? 0x40 : 0;
}
