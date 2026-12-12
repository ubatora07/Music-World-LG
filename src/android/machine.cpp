#include "machine.hpp"

#include <unicorn/unicorn.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstring>
#include <ctime>
#include <exception>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mw {
namespace {

static_assert(std::endian::native == std::endian::little);

// The game code uses virtual addresses relative to this file offset.
constexpr uint32_t origin = 0xBA4;
constexpr uint32_t ram = 0x01000000;
constexpr uint32_t heapBase = 0x02000000;
constexpr uint32_t services = 0x03000000;
constexpr uint32_t methods = services + 0x1000;
constexpr uint32_t traps = 0x03100000;
constexpr uint32_t returnPC = 0x03300000;
constexpr uint32_t stackTop = 0x035FFFF0;
constexpr uint32_t lcd = 0x03600000;
constexpr uint32_t lcdBytes = 240 * 400 * 2;
constexpr uint32_t saveBytes = 4096;
constexpr uint32_t russianMain = 0x01740000;
constexpr uint32_t russianExtra = 0x0103F590;

void check(uc_err err, const char* op) {
    if (err != UC_ERR_OK)
        throw std::runtime_error(std::string("Unicorn ") + op + ": " + uc_strerror(err));
}

struct CloseCPU {
    void operator()(uc_engine* cpu) const noexcept { uc_close(cpu); }
};

// Use the local date at startup, then advance it solely in emulated time.
// This also isolates the game from daylight-saving or system clock changes.
struct HandsetClock {
    std::chrono::sys_days startDay;
    uint32_t startSeconds;

    HandsetClock() {
        const auto stamp = std::time(nullptr);
        std::tm local{};
#if defined(_WIN32)
        if (localtime_s(&local, &stamp) != 0)
#else
        if (!localtime_r(&stamp, &local))
#endif
            throw std::runtime_error("Cannot initialize the handset clock");
        using namespace std::chrono;
        startDay = sys_days{year{local.tm_year + 1900} / month{static_cast<unsigned>(local.tm_mon + 1)} /
                            day{static_cast<unsigned>(local.tm_mday)}};
        startSeconds = static_cast<uint32_t>(local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec);
    }
};

} // namespace

struct Machine::Impl {
    std::unique_ptr<uc_engine, CloseCPU> cpu;
    std::exception_ptr serviceError;
    HandsetClock clock;
    std::vector<uint8_t> profile;
    Save save;
    Audio audio;
    std::unordered_map<uint32_t, uint32_t> allocations;
    std::unordered_map<uint32_t, std::vector<uint32_t>> recycled;
    uint32_t heap = heapBase;
    uint32_t language = 0;
    uint64_t ticks = 0;
    uint64_t elapsed = 0;
    uint64_t presents = 0;
    bool exited = false;

    Impl(Bytes pxo, Bytes ruData, Bytes initial, Save onSave, Audio onAudio, uint32_t testStartSeconds)
        : save(std::move(onSave)), audio(std::move(onAudio)) {
        if (testStartSeconds != UINT32_MAX) {
            // Recorded QA inputs include time-dependent boss gestures.
            clock.startSeconds = testStartSeconds % 86400;
            clock.startDay = std::chrono::sys_days{std::chrono::year{2026} / 12 / 12};
        }
        if (pxo.size() != 8443061)
            throw std::invalid_argument("Unexpected Music World PXO size");
        if (!initial.empty()) {
            if (initial.size() != saveBytes)
                throw std::invalid_argument("Unexpected Music World save size");
            profile.assign(initial.begin(), initial.end());
        }
        uc_engine* engine = nullptr;
        check(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &engine), "open");
        cpu.reset(engine);
        check(uc_ctl_set_cpu_model(engine, UC_CPU_ARM_926), "CPU selection");

        const auto raw = pxo.subspan(origin);
        map(0, 0x810000, UC_PROT_READ | UC_PROT_EXEC);
        write(0, raw);
        map(ram, 0x800000, UC_PROT_READ | UC_PROT_WRITE);
        write(ram + 0x1010, raw.subspan(0x10734C, 0x80C8CC - 0x10734C));
        map(heapBase, 0x1000000, UC_PROT_READ | UC_PROT_WRITE);
        map(services, 0x100000, UC_PROT_READ);
        map(traps, 0x200000, UC_PROT_READ | UC_PROT_EXEC);
        map(returnPC, 0x400000, UC_PROT_READ | UC_PROT_WRITE);
        installServices();
        uc_hook intr{};
        check(uc_hook_add(engine, &intr, UC_HOOK_INTR, reinterpret_cast<void*>(&interrupt), this, 1, 0),
              "interrupt hook");
        uc_hook blitHook{};
        check(uc_hook_add(engine, &blitHook, UC_HOOK_CODE, reinterpret_cast<void*>(&onBlit), this,
                          0x32DA, 0x32DA), "blit hook");
        uc_hook fillHook{};
        check(uc_hook_add(engine, &fillHook, UC_HOOK_CODE, reinterpret_cast<void*>(&onFill), this,
                          0x19BE, 0x19BE), "solid fill hook");
        uc_hook mirroredHook{};
        check(uc_hook_add(engine, &mirroredHook, UC_HOOK_CODE, reinterpret_cast<void*>(&onBlit), this,
                          0x3F3E, 0x3F3E), "mirrored blit hook");
        words(services + 0x900, {services, 0, 0});
        call(origin + 0x1B4DC, services + 0x900);
        if (!ruData.empty())
            installRussian(ruData);
    }

    void map(uint32_t addr, uint32_t length, uint32_t flags) {
        check(uc_mem_map(cpu.get(), addr, length, flags), "map");
    }

    void write(uint32_t addr, Bytes data) {
        if (!data.empty())
            check(uc_mem_write(cpu.get(), addr, data.data(), data.size()), "write");
    }

    void words(uint32_t addr, std::initializer_list<uint32_t> values) {
        check(uc_mem_write(cpu.get(), addr, values.begin(), values.size() * sizeof(uint32_t)),
              "write words");
    }

    void read(uint32_t addr, std::span<uint8_t> buf) const {
        if (!buf.empty())
            check(uc_mem_read(cpu.get(), addr, buf.data(), buf.size()), "read");
    }

    uint32_t rd(uint32_t addr) const {
        uint32_t v{};
        check(uc_mem_read(cpu.get(), addr, &v, sizeof(v)), "read word");
        return v;
    }

// The PXO already does clipping and chooses which frame and palette to draw.
    // Accelerate the normal (unrotated) keyed indexed-color blitter only.
    std::vector<uint8_t> spriteSource = std::vector<uint8_t>(240 * 400 + 2);
    std::vector<uint16_t> spriteOutput = std::vector<uint16_t>(240 * 400);
    static void onBlit(uc_engine* cpu, uint64_t address, uint32_t, void* context) noexcept {
        auto& self = *static_cast<Impl*>(context);
        try {
            self.blit(address == 0x3F3E);
        } catch (...) {
            self.serviceError = std::current_exception();
            uc_emu_stop(cpu);
        }
    }

    void blit(bool mirrored) {
        const int ids[] = {UC_ARM_REG_SP, UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7};
        uint32_t sp{}, bpp{}, firstY{}, dst{}, transparent{};
        void* values[] = {&sp,&bpp,&firstY,&dst,&transparent};
        check(uc_reg_read_batch(cpu.get(),ids,values,5),"blit input");
        uint32_t stack[41];
        check(uc_mem_read(cpu.get(),sp,stack,sizeof stack),"blit stack");
        const uint32_t w=stack[10], h=stack[9], firstX=stack[8], stride=stack[5]*2,
                       source=stack[23], palette=stack[24], pitchBits=stack[40], mask=stack[2];
        // Unusual layouts or accesses are left to the regular ARM path.
        if ((bpp!=1 && bpp!=2 && bpp!=4 && bpp!=8) || mask!=(1u<<bpp)-1 || w==0 || w>240 ||
            h==0 || h>400 || stride!=480 || firstX>4096 || firstY>4096 ||
            pitchBits==0 || pitchBits>4096*8 || pitchBits%bpp!=0 ||
            dst+stride*h!=stack[16] || ((dst|palette)&1)) return;
        const uint32_t startBit=firstY*pitchBits+firstX*bpp;
        const uint32_t endBit=startBit+(h-1)*pitchBits+w*bpp;
        const uint32_t skip=startBit/8, count=(endBit+7)/8-skip, bytes=(h-1)*stride+w*2;
        if (count>spriteSource.size() || source>UINT32_MAX-(endBit+7)/8) return;
        uint16_t colors[256];
        if (uc_mem_read(cpu.get(),source+skip,spriteSource.data(),count)!=UC_ERR_OK ||
            uc_mem_read(cpu.get(),palette,colors,2*(mask+1))!=UC_ERR_OK ||
            uc_mem_read(cpu.get(),dst,spriteOutput.data(),bytes)!=UC_ERR_OK) return;
        uint32_t lastIndex=0;
        for (uint32_t y=0; y<h; ++y) {
            auto* out=spriteOutput.data()+y*(stride/2);

            uint32_t bit=(startBit%8)+y*pitchBits;
            for (uint32_t x=0;x<w;++x,bit+=bpp) {
                const uint32_t index=(spriteSource[bit>>3]>>(8-bpp-(bit&7)))&mask;
                const auto col = mirrored ? w - x - 1 : x;

                if (index!=transparent)out[col]=colors[index];
                lastIndex=index;
            }
        }
        check(uc_mem_write(cpu.get(),dst,spriteOutput.data(),bytes),"blit pixels");

        // Restore the exact end-of-loop CPU state and let the guest's own
        // epilogue restore the caller's registers.
        uint32_t bottom=dst+stride*h, end=mirrored?bottom-stride-2:bottom-stride+w*2, y=firstY+h;
        uint32_t r3=lastIndex==transparent?mask:palette, ip=source+endBit/8, pc=mirrored?0x3F9D:0x3337;
        words(sp+0x3C,{end});
        const int output[]={UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3,
                            UC_ARM_REG_R5,UC_ARM_REG_R6,UC_ARM_REG_R12};
        void* result[]={&bottom,&end,&end,&r3,&y,&bottom,&ip};
        check(uc_reg_write_batch(cpu.get(),output,result,7),"blit return");
        check(uc_reg_write(cpu.get(),UC_ARM_REG_PC,&pc),"blit resume");
    }

static void onFill(uc_engine* cpu, uint64_t, uint32_t, void* context) noexcept {
        auto& self = *static_cast<Impl*>(context);
        try {
            self.fillRect();
        } catch (...) {
            self.serviceError = std::current_exception();
            uc_emu_stop(cpu);
        }
    }

    void fillRect() {
        const int ids[] = {UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3,UC_ARM_REG_R4,UC_ARM_REG_R6};
        uint32_t dst{},last{},skip{},lo{},hi{},size{};
        void* values[] = {&dst,&last,&skip,&lo,&hi,&size};
        check(uc_reg_read_batch(cpu.get(),ids,values,6),"solid fill input");
        constexpr uint32_t stride=480;
        if (dst>last || ((size|dst)&1) || size>=stride || size+skip+2!=stride ||
            (last-dst)%stride || last-dst>=400*stride || last>UINT32_MAX-stride) return;
        const auto bytes=last-dst+size+2;
        if (skip && uc_mem_read(cpu.get(),dst,spriteOutput.data(),bytes)!=UC_ERR_OK) return;
        uint16_t color=static_cast<uint16_t>(lo|(hi<<8));
        if (skip) {
            for(uint32_t pos=0;pos<=last-dst;pos+=stride)
                std::fill_n(spriteOutput.data()+pos/2,size/2+1,color);
        } else {
            std::fill_n(spriteOutput.data(),bytes/2,color);
        }
        check(uc_mem_write(cpu.get(),dst,spriteOutput.data(),bytes),"solid fill");
        const uint32_t r0=last+stride,r5=last+size,pc=0x19D1;
        check(uc_reg_write(cpu.get(),UC_ARM_REG_R0,&r0),"solid fill R0");
        check(uc_reg_write(cpu.get(),UC_ARM_REG_R5,&r5),"solid fill R5");
        check(uc_reg_write(cpu.get(),UC_ARM_REG_PC,&pc),"solid fill resume");
    }

    void installServices() {
        // Each service has a method table. Each method has a separate pair
        // of ARM instructions (SVC, BX LR) so its address identifies the call.
        std::vector<uint32_t> table(512);
        const auto store = [&](uint32_t addr) {
            check(uc_mem_write(cpu.get(), addr, table.data(), table.size() * sizeof(uint32_t)),
                  "install services");
        };
        for (uint32_t i = 0; i < table.size(); ++i)
            table[i] = methods + 0x800 * i;
        store(services);
        table.resize(512 * 512);
        for (uint32_t i = 0; i < table.size(); ++i)
            table[i] = traps + 8 * i;
        store(methods);
        table.resize(2 * 512 * 512);
        for (uint32_t i = 0; i < table.size(); i += 2) {
            table[i] = 0xEF000000;
            table[i + 1] = 0xE12FFF1E;
        }
        store(traps);
    }

    void installRussian(Bytes packed) {
        // russian.bin is compressed and contains an address table followed
        // by two banks of LG sprites. Redirect only the in-memory PT slot.
        std::vector<uint8_t> data(0x100000);
        uLongf length = static_cast<uLongf>(data.size());
        if (packed.size() > data.size() ||
            uncompress(data.data(), &length, packed.data(), static_cast<uLong>(packed.size())) != Z_OK ||
            length < 8)
            throw std::invalid_argument("Cannot unpack Music World localization");
        data.resize(length);
        auto word = [&](size_t pos) {
            uint32_t result;
            std::memcpy(&result, data.data() + pos, sizeof(result));
            return result;
        };
        const uint32_t split = word(0);
        const uint32_t count = word(4);
        if (count != 125 || count > (data.size() - 8) / 8)
            throw std::invalid_argument("Invalid localization table");
        const auto sprites = Bytes(data).subspan(8 + 8 * count);
        if (split > sprites.size() || split > 0xC0000 || sprites.size() - split > 0x17DD00 - 0x146470)
            throw std::invalid_argument("Localization bank is too large");
        write(russianMain, sprites.first(split));
        write(russianExtra, sprites.subspan(split));
        for (uint32_t i = 0; i < count; ++i) {
            const auto slot = word(8 + 8 * i);
            const auto ptr = word(12 + 8 * i);
            if (slot < ram || slot > ram + 0x800000 - 4 ||
                (ptr - russianMain >= split && ptr - russianExtra >= sprites.size() - split))
                throw std::invalid_argument("Invalid localized sprite address");
            words(slot, {ptr});
        }
        language = 15;
    }

    uint32_t reg(int index) const {
        uint32_t v{};
        check(uc_reg_read(cpu.get(), index, &v), "read register");
        return v;
    }

    void call(uint32_t filePos, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
        const int ids[] = {UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                           UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_LR};
        uint32_t d = 0, sp = stackTop, lr = returnPC;
        void* values[] = {&a, &b, &c, &d, &sp, &lr};
        check(uc_reg_write_batch(cpu.get(), ids, values, 6), "initialize registers");
        serviceError = nullptr;
        const uc_err status = uc_emu_start(cpu.get(), (filePos - origin) | 1U, returnPC, 0, 0);
        if (serviceError)
            std::rethrow_exception(serviceError);
        check(status, "run");
        if (reg(UC_ARM_REG_PC) != returnPC)
            throw std::runtime_error("Music World did not return from a guest call");
    }

    static void interrupt(uc_engine* cpu, uint32_t, void* context) noexcept {
        auto& self = *static_cast<Impl*>(context);
        try {
            const int ids[] = {UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3};
            uint32_t pc{}, a{}, b{}, c{}, d{};
            void* values[] = {&pc, &a, &b, &c, &d};
            check(uc_reg_read_batch(cpu, ids, values, 5), "service arguments");
            const uint32_t offset = pc - 4 - traps;
            if (offset >= returnPC - traps || (offset & 7) != 0)
                throw std::runtime_error("Unexpected Music World service address");
            const uint32_t result = self.service((offset >> 12) * 4, (offset & 0xFFF) / 2, a, b, c, d);
            check(uc_reg_write(cpu, UC_ARM_REG_R0, &result), "service result");
        } catch (...) {
            // Never unwind C++ exceptions through Unicorn's C/JIT frames.
            self.serviceError = std::current_exception();
            uc_emu_stop(cpu);
        }
    }

    uint32_t allocate(uint32_t size) {
        auto& reuse = recycled[size];
        uint32_t addr;
        if (!reuse.empty()) {
            addr = reuse.back();
            reuse.pop_back();
        } else {
            const auto bytes = (uint64_t(size) + 15) & ~uint64_t(15);
            if (bytes >= services - heap)
                throw std::runtime_error("Music World heap exhausted");
            addr = heap;
            heap += static_cast<uint32_t>(bytes);
        }
        allocations[addr] = size;
        return addr;
    }

    void writeTime(uint32_t dest) {
        using namespace std::chrono;
        const uint32_t secondsSinceMidnight = clock.startSeconds + static_cast<uint32_t>(elapsed / 1000);
        const auto date = clock.startDay + days{secondsSinceMidnight / 86400};
        const year_month_day calendar{date};
        const uint32_t second = secondsSinceMidnight % 60;
        // Keep hours monotonic even across midnight: the game subtracts
        // time-of-day values to calculate song position.
        words(dest, {static_cast<uint32_t>(int(calendar.year())), unsigned(calendar.month()),
                     unsigned(calendar.day()), weekday{date}.c_encoding(), secondsSinceMidnight / 3600,
                     (secondsSinceMidnight / 60) % 60, second});
        // The guest itself adds 50 ms after polling the RTC. Seed the last
        // second and fractional millisecond fields to avoid a stale phase
        // after switching from a menu that stopped polling.
        words(0x0100A670, {second, static_cast<uint32_t>(elapsed % 1000) - 50U});
    }

    uint32_t service(uint32_t group, uint32_t method, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        if (group == 0x708 && method == 8) {
            exited = true;
            return 1;
        }
        if (group == 0x1C && method == 0x18)
            return lcd;
        if (group == 0x1C && method == 0x0C) {
            ++presents;
            return 1;
        }
        if (group == 0x2C && method == 0)
            return allocate(a);
        if (group == 0x2C && method == 4) {
            if (auto it = allocations.find(a); it != allocations.end()) {
                recycled[it->second].push_back(a);
                allocations.erase(it);
            }
            return 1;
        }
        if (group == 0x44 && method == 0) {
            words(b + 4, {a == 0x8F ? language : 0U});
            return 1;
        }
        if (group == 0x68 && method == 0x30) {
            std::array<uint8_t, 150> name{};
            read(b, name);
            size_t len = 0;
            while (len < name.size()) {
                len += 2;
                if (!name[len - 2] && !name[len - 1])
                    break;
            }
            write(a, Bytes(name).first(len));
            return a;
        }
        if (group == 0x38) {
            // The guest chooses when to commit its one 4 KiB save.
            if (method == 4)
                return !profile.empty();
            if (method == 0x1C && !profile.empty()) {
                const uint32_t len = std::min(c, saveBytes);
                write(b, Bytes(profile).first(len));
                return len;
            }
            if (method == 0x20 && c == saveBytes) {
                profile.resize(saveBytes);
                read(b, profile);
                if (save)
                    save(profile);
                return c;
            }
            return 1;
        }
        if (group == 0x154)
            return audio ? audio(method, a, b, c, d) : uint32_t(method == 0x38);
        if (group == 0x30 && method == 0x0C)
            return methods + 0x800 * 450;
        if (group == 0x50 && method == 0x0C) {
            writeTime(a);
            return 1;
        }
        if (group == 0x14 && method == 0x0C)
            return 1;
        if (group == 0x6C && method == 0x38) {
            words(c + 0x131C, {6});
            words(c + 0x84, {0});
            return 1;
        }
        return 0;
    }
};

Machine::Machine(Bytes pxo, Bytes ruData, Bytes save, Save onSave, Audio audio, uint32_t time)
    : p_(std::make_unique<Impl>(pxo, ruData, save, std::move(onSave), std::move(audio), time)) {
}
Machine::~Machine() = default;
Machine::Machine(Machine&&) noexcept = default;
Machine& Machine::operator=(Machine&&) noexcept = default;

void Machine::boot() {
    p_->call(0x1320);
}

void Machine::frame() {
    p_->elapsed += timestep();
    ++p_->ticks;
    p_->call(0x1976);
}

void Machine::touch(int x, int y, int state) {
    if (x < 0 || x >= 240 || y < 0 || y >= 400 || state < 0 || state > 2)
        throw std::invalid_argument("Invalid LG touch event");
    p_->call(0x1548, static_cast<uint32_t>(state), static_cast<uint32_t>(x), static_cast<uint32_t>(y));
}

int Machine::timestep() const {
    return rd(0x01001030) == 1 ? 50 : 10;
}
uint64_t Machine::frames() const {
    return p_->ticks;
}
uint64_t Machine::now() const {
    return p_->elapsed;
}
uint64_t Machine::video() const {
    return p_->presents;
}
bool Machine::exiting() const {
    return p_->exited;
}
uint32_t Machine::rd(uint32_t addr) const {
    return p_->rd(addr);
}
void Machine::read(uint32_t addr, std::span<uint8_t> buf) const {
    p_->read(addr, buf);
}

void Machine::readLCD(std::span<uint8_t> buf) const {
    if (buf.size() < lcdBytes)
        throw std::invalid_argument("LCD buffer is too small");
    read(lcd, buf.first(lcdBytes));
}

} // namespace mw
