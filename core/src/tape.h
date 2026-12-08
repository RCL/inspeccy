#pragma once
#include <stdint.h>
#include <memory>
#include <string>
#include <vector>

struct Z80State;
struct MemoryBus;

// .tap tape player. A .tap file is a sequence of length-prefixed blocks; each
// block body is [flag] [data...] [checksum], flag $00 = header, $FF = data.
// Two ways to play it:
//
// Trap (the default, "instant load"): the 48K ROM's LD-BYTES routine ($0556)
// is intercepted and each load is satisfied from the current block directly
// (see HandleLdBytes). Standard-speed ROM-loader tapes only; the ROM loader
// itself never runs, so there is no loading time and no border stripes.
//
// Pulse (--tap-mode pulse): the tape is rendered once into the times of its
// level changes, with the ROM's standard timings, and every read of port $FE
// takes bit 6 (EAR) from it. Nothing is trapped: the ROM's LD-BYTES - or any
// loader that reads the port itself - does the work at real tape speed, so
// the border stripes, the "Program:" lines and the loading time are the real
// thing and a video capture shows them.
struct TapePlayer
{
  public:
	// Parse a .tap file into blocks. Returns false + sets OutError on a
	// malformed file (bad length prefix / truncated block).
	bool Load(const char* Path, std::string& OutError);

	size_t BlockCount() const
	{
		return m_Blocks.size();
	}
	size_t Cursor() const
	{
		return m_Cursor;
	}
	void SetCursor(size_t C)
	{
		m_Cursor = C;
	}
	bool AtEnd() const
	{
		return m_Cursor >= m_Blocks.size();
	}

	// RequestAF holds the caller's flag byte and carry (LOAD or VERIFY).
	// Inside LD-BYTES these live in AF'; with Z set the ROM uses the first
	// tape byte as data. RET uses the live stack so the ROM can run its cleanup.
	void HandleLdBytes(Z80State& InOutCpu, MemoryBus& InOutMem, uint16_t RequestAF, bool bCheckFlag = true);

	uint64_t BytesDelivered() const
	{
		return m_BytesDelivered;
	}
	uint64_t BlocksDelivered() const
	{
		return m_BlocksDelivered;
	}
	// Resume: the counters as a dump recorded them.
	void RestoreCounters(uint64_t BytesDelivered, uint64_t BlocksDelivered)
	{
		m_BytesDelivered = BytesDelivered;
		m_BlocksDelivered = BlocksDelivered;
	}

	// ---- pulse mode ----

	// Switching it on renders the loaded blocks into edge times (see
	// BuildEdges); the trap is then left alone by the dispatcher.
	void SetPulseMode(bool bOn);
	bool IsPulseMode() const
	{
		return m_bPulseMode;
	}

	// The tape motor. Armed at a CPU cycle (main.cpp: the frame the auto-typed
	// LOAD "" begins); the first port $FE read at or after that cycle starts
	// the tape at that read's emulated wall time. Wall time rather than cycles
	// so a turbo change does not speed the tape up, and a dump taken mid-load
	// resumes at the same place on the same clock.
	void ArmMotor(uint64_t Cycle)
	{
		m_MotorArmCycle = Cycle;
	}
	uint64_t MotorArmCycle() const
	{
		return m_MotorArmCycle;
	}
	bool MotorStarted() const
	{
		return m_bMotorStarted;
	}
	uint64_t MotorStartNanos() const
	{
		return m_MotorStartNanos;
	}
	void RestoreMotor(uint64_t ArmCycle, bool bStarted, uint64_t StartNanos)
	{
		m_MotorArmCycle = ArmCycle;
		m_bMotorStarted = bStarted;
		m_MotorStartNanos = StartNanos;
	}

	// The EAR level for a port $FE read at the given CPU cycle and emulated
	// wall time: $40 (bit 6 set) or 0. Starts the motor when it is due.
	uint8_t EarBit(uint64_t Cycle, uint64_t NowNanos);

	size_t EdgeCount() const
	{
		return m_Edges ? m_Edges->size() : 0;
	}
	// Nanoseconds from motor start to the last edge: how long the tape plays.
	uint64_t LengthNanos() const
	{
		return (m_Edges && !m_Edges->empty()) ? m_Edges->back() : 0;
	}

  private:
	void BuildEdges();

	std::vector<std::vector<uint8_t>> m_Blocks; // each = one block body (flag..checksum)
	size_t m_Cursor = 0;
	uint64_t m_BytesDelivered = 0;
	uint64_t m_BlocksDelivered = 0;

	// Pulse mode. Edge times in nanoseconds from motor start, one per level
	// change, ascending; the level before the first edge is low. Shared so a
	// checkpoint copy of the player (replay.cpp) does not duplicate them.
	bool m_bPulseMode = false;
	std::shared_ptr<const std::vector<uint64_t>> m_Edges;
	uint64_t m_MotorArmCycle = UINT64_MAX;
	bool m_bMotorStarted = false;
	uint64_t m_MotorStartNanos = 0;
};
