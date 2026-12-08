#include "ay.h"
#include "bmp.h"
#include "io.h"
#include "memory.h"
#include "z80.h"
#include <cstdio>
#include <memory>
#include <vector>

static std::vector<uint8_t> BeamAcrossTurbo(bool turbo)
{
    auto mem = std::make_unique<MemoryBus>();
    mem->SetIsNext(true);
    mem->WriteNextReg(0x68, 0x80);
    mem->WriteNextReg(0x4a, 0xe0);
    constexpr uint64_t period = 312 * 224, origin = 1000000;
    mem->SetFrameIntPeriodHint(period);
    mem->SetFrameIntPhase(origin % period);
    AyState ay;
    BeamDrawer beam;
    beam.Configure(period, 312, 64);
    IoContext io{*mem, nullptr, nullptr, ay, nullptr, nullptr, nullptr, nullptr,
        nullptr, &beam, false, false, false};
    Z80State cpu;
    io.m_Cpu = &cpu;
    cpu.m_Cycles = origin;
    cpu.m_FrameIntPeriod = period;
    cpu.m_NextFrameIntCycle = origin + period;
    struct Context { MemoryBus* m; BeamDrawer* b; } ctx{mem.get(), &beam};
    mem->SetBeamBoundaryHook([](void* p, uint64_t c) {
        auto& x = *static_cast<Context*>(p); x.b->FlushTo(*x.m, nullptr, c);
    }, &ctx);
    beam.FlushTo(*mem, nullptr, origin);
    cpu.m_Cycles += 100 * 224;
    mem->WriteNextReg(0x4a, 3, 0, cpu.m_Cycles);
    cpu.m_Cycles += 35;
    if (turbo) RescaleVideoClock(io, 3.5, 28);
    cpu.m_Cycles += 40 * 224 * (turbo ? 8 : 1);
    mem->WriteNextReg(0x4a, 0x1c, 0, cpu.m_Cycles);
    if (turbo) RescaleVideoClock(io, 28, 3.5);
    beam.FlushTo(*mem, nullptr, cpu.m_NextFrameIntCycle);
    std::vector<uint8_t> pixels(320 * 256 * 3);
    if (!beam.CopyCompletedBgr(pixels.data(), 960)) return {};
    return pixels;
}

int main()
{
    // A non-HALT instruction can finish after INT rises. That acceptance
    // delay belongs to the CPU, and must not move the hardware raster.
    {
        auto mem = std::make_unique<MemoryBus>();
        mem->Map128K(0, false);
        mem->SetPixelAccurate(true);
        AyState ay;
        IoContext io{*mem, nullptr, nullptr, ay, nullptr, nullptr, nullptr, nullptr,
            nullptr, nullptr, false, false, false};
        Z80State cpu;
        cpu.PC = 0x8000;
        cpu.SP = 0xff00;
        cpu.IM = 1;
        cpu.IFF1 = cpu.IFF2 = 1;
        cpu.m_Cycles = 1010;
        cpu.m_FrameIntPeriod = 1000;
        cpu.m_NextFrameIntCycle = 1000;
        cpu.m_IntWindow = 32;
        io.m_Cpu = &cpu;
        io.m_bUntilPc = true;
        io.m_UntilPc = 0x0038;
        uint64_t budget = cpu.m_Cycles + 100;
        RunUntil(cpu, io, budget);
        if (cpu.PC != 0x0038 || mem->FrameIntPhase() != 0) return 9;
        puts("PASS: delayed CPU interrupt acceptance preserves the ULA frame origin");
    }
    const auto slow = BeamAcrossTurbo(false), fast = BeamAcrossTurbo(true);
    if (slow.empty() || slow != fast) return 8;
    puts("PASS: speed changes preserve already-drawn pixels and later beam positions");
    auto mem = std::make_unique<MemoryBus>();
    AyState ay;
    IoContext io{*mem, nullptr, nullptr, ay, nullptr, nullptr, nullptr, nullptr,
        nullptr, nullptr, false, false, false};
    Z80State cpu;
    io.m_Cpu = &cpu;
    cpu.m_Cycles = 1000000;
    cpu.m_FrameIntPeriod = 71680;
    cpu.m_NextFrameIntCycle = cpu.m_Cycles + 40000;
    cpu.m_IntWindow = 32;
    cpu.m_bLineIntEnabled = true;
    cpu.m_NextLineIntCycle = cpu.m_Cycles + 10000;
    io.m_NextBeamFrameCycle = cpu.m_NextFrameIntCycle;
    mem->Copper().m_NextFireCycle = cpu.m_Cycles + 200;
    RescaleVideoClock(io, 3.5, 28);
    if (cpu.m_FrameIntPeriod != 573440 || cpu.m_NextFrameIntCycle != 1320000 ||
        io.m_NextBeamFrameCycle != 1320000 || cpu.m_NextLineIntCycle != 1080000 ||
        cpu.m_IntWindow != 256 || mem->Copper().m_NextFireCycle != 1001600) return 1;
    // Spend 800 fast cycles (100 slow cycles), then return to 3.5 MHz.
    cpu.m_Cycles += 800;
    RescaleVideoClock(io, 28, 3.5);
    if (cpu.m_NextFrameIntCycle - cpu.m_Cycles != 39900 ||
        cpu.m_NextLineIntCycle - cpu.m_Cycles != 9900 ||
        mem->Copper().m_NextFireCycle - cpu.m_Cycles != 100 ||
        mem->FrameOriginFor(cpu.m_Cycles, 71680) != cpu.m_NextFrameIntCycle - 71680) return 2;
    // A change during the interrupt pulse must not postpone that interrupt.
    cpu.m_Cycles = cpu.m_NextFrameIntCycle + 8;
    mem->Copper().m_NextFireCycle = UINT64_MAX;
    RescaleVideoClock(io, 3.5, 28);
    if (cpu.m_Cycles - cpu.m_NextFrameIntCycle != 64 ||
        cpu.m_IntWindow != 256 || mem->Copper().m_NextFireCycle != UINT64_MAX) return 3;
    puts("PASS: turbo preserves frame phase, active IRQ pulse, line IRQ and copper deadlines");
    // Repeated non-divisible turbo intervals used to round a fraction of a
    // slow T-state away every frame, changing R-driven effects over time.
    cpu.m_Cycles = 1000000;
    cpu.m_FrameIntPeriod = 71680;
    cpu.m_NextFrameIntCycle = 2000000;
    cpu.m_FrameIntSubcycle = 0;
    for (int i = 0; i < 1000; ++i)
    {
        RescaleVideoClock(io, 3.5, 28);
        cpu.m_Cycles += 103;
        RescaleVideoClock(io, 28, 3.5);
    }
    // 103000 fast ticks = 12875 slow ticks, with no accumulated rounding.
    if (cpu.m_NextFrameIntCycle - cpu.m_Cycles != 1000000 - 12875 || cpu.m_FrameIntSubcycle != 0) return 7;
    // The same classic RAM access must have the same contention under the
    // corresponding Next ULA timing; turbo/NR08/Pentagon must disable it.
    auto classic = std::make_unique<MemoryBus>();
    mem->SetIsNext(true);
    mem->Map128K(0, false);
    mem->SetCyclePtr(&cpu.m_Cycles);
    classic->SetCyclePtr(&cpu.m_Cycles);
    cpu.m_FrameIntPeriod = 70908;
    cpu.m_NextFrameIntCycle = 70908;
    mem->ConfigureContention(4, 8944, 224, &cpu.m_NextFrameIntCycle, &cpu.m_FrameIntPeriod);
    for (int kind = 1; kind <= 3; ++kind)
    {
        classic->ConfigureContention(kind, kind==1 ? 8944 : kind==2 ? 8874 : 8877,
            kind==1 ? 224 : 228, &cpu.m_NextFrameIntCycle, &cpu.m_FrameIntPeriod);
        mem->WriteNextReg(0x03, uint8_t(0x80 | (kind << 4)));
        mem->WriteNextReg(0x08, 0x80);
        mem->SetNextCpuSpeed(0);
        for (uint8_t bank : {uint8_t(0), uint8_t(5), uint8_t(6), uint8_t(7)})
        {
            if (kind == 1 && bank != 0) continue; // 48K has no C000 paging
            classic->Map128K(bank, false);
            mem->WritePort7FFD(bank);
            for (cpu.m_Cycles = 14300; cpu.m_Cycles < 15000; ++cpu.m_Cycles)
            {
                for (uint16_t addr : {uint16_t(0x4000), uint16_t(0x8000), uint16_t(0xc000)})
                {
                    classic->Rd(addr); mem->Rd(addr);
                    const auto a = classic->TakeContentionPenalty(), b = mem->TakeContentionPenalty();
                    if (a != b)
                    {
                        std::fprintf(stderr, "contention kind %d bank %u address %04x cycle %llu: %llu vs %llu\n",
                            kind, bank, addr, (unsigned long long)cpu.m_Cycles,
                            (unsigned long long)a, (unsigned long long)b);
                        return 4;
                    }
                }
            }
        }
    }
    for (uint8_t speed : {uint8_t(0),uint8_t(1),uint8_t(2),uint8_t(3)})
    {
        mem->SetNextCpuSpeed(speed);
        mem->WriteNextReg(0x08, 0xc0);
        mem->Rd(0x4000);
        if (mem->TakeContentionPenalty() != (speed == 3 ? 1 : 0)) return 5;
    }
    mem->SetNextCpuSpeed(0);
    mem->WriteNextReg(0x08, 0x80);
    mem->WriteNextReg(0x03, 0xc0);
    for (cpu.m_Cycles = 14300; cpu.m_Cycles < 15000; ++cpu.m_Cycles)
    {
        mem->Rd(0x4000);
        if (mem->TakeContentionPenalty()) return 6;
    }
    puts("PASS: Next classic ULA contention, bank selection, turbo and disable controls");
}
