#include "jit_memory.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <dirent.h>
#include <unistd.h>
#elif defined(__unix__) || defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

#if defined(__APPLE__) && TARGET_OS_IPHONE && !TARGET_OS_SIMULATOR
#define G2C_JIT_IOS_DEVICE 1
extern "C" int csops(pid_t pid, unsigned int ops, void* useraddr, size_t usersize);
#else
#define G2C_JIT_IOS_DEVICE 0
#endif

namespace g2c {

namespace {

std::mutex gStatusLock;
std::string gStatus = "interpreter (no JIT requested)";

void setStatus(const std::string& s) {
    std::lock_guard<std::mutex> lock(gStatusLock);
    gStatus = s;
}

std::size_t pageRound(std::size_t n) {
#if defined(__unix__) || defined(__APPLE__)
    const long p = sysconf(_SC_PAGESIZE);
    const std::size_t page = p > 0 ? static_cast<std::size_t>(p) : 16384;
#else
    const std::size_t page = 16384;
#endif
    return (n + page - 1) / page * page;
}

void flushCode(const JitCode& code, const void* rx, std::size_t n) {
#if defined(__APPLE__)
    if (code.rw != code.rx) sys_dcache_flush(code.rw + (static_cast<const std::uint8_t*>(rx) - code.rx), n);
    sys_icache_invalidate(const_cast<void*>(rx), n);
#elif defined(__GNUC__)
    // (one mapping: cleaning the data cache and invalidating the instruction cache by its address)
    (void)code;
    __builtin___clear_cache(static_cast<char*>(const_cast<void*>(rx)), static_cast<char*>(const_cast<void*>(rx)) + n);
#else
    (void)code, (void)rx, (void)n;
#endif
}

// Runs "mov w0, #42; ret" from the new memory: the memory is executable and the alias reaches it.
bool probe(JitCode& code) {
#if defined(__aarch64__) || defined(_M_ARM64)
    const std::uint32_t words[2] = {0x52800540u, 0xD65F03C0u};
    jitBeginWrite(code);
    std::memcpy(code.rw, words, sizeof words);
    jitEndWrite(code, code.rx, sizeof words);
    using Fn = int (*)();
    const int r = reinterpret_cast<Fn>(reinterpret_cast<std::uintptr_t>(code.rx))();
    return r == 42;
#else
    (void)code;
    return true;
#endif
}

#if G2C_JIT_IOS_DEVICE
constexpr unsigned kCsOpsStatus = 0;
constexpr std::uint32_t kCsDebugged = 0x10000000u;

bool csDebugged() {
    std::uint32_t flags = 0;
    return csops(getpid(), kCsOpsStatus, &flags, sizeof flags) == 0 && (flags & kCsDebugged);
}

// A debugger is attached right now (P_TRACED), as opposed to having been attached once.
bool traced() {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    struct kinfo_proc info;
    std::memset(&info, 0, sizeof info);
    std::size_t size = sizeof info;
    return sysctl(mib, 4, &info, &size, nullptr, 0) == 0 && (info.kp_proc.p_flag & P_TRACED);
}

int iosMajor() {
    char v[64] = {};
    std::size_t n = sizeof v - 1;
    if (sysctlbyname("kern.osproductversion", v, &n, nullptr, 0) != 0) return 0;
    return std::atoi(v);
}

// The Trusted Execution Monitor (iOS 26 on A15 / M2 and later): the debugger must prepare every
// executable page. Found by its firmware image in the preboot volume: 0 no, 1 yes, 2 unknown (iOS 26
// or later and the volume cannot be read from the app's sandbox).
int deviceHasTxm() {
    if (iosMajor() < 26) return 0;
    bool checked = false, has = false;
    auto scan = [&](const char* base, std::size_t uuidLen) {
        DIR* d = opendir(base);
        if (!d) return;
        while (dirent* e = readdir(d)) {
            if (std::strlen(e->d_name) != uuidLen) continue;
            std::string path = std::string(base) + "/" + e->d_name;
            if (uuidLen == 36) {  // /System/Volumes/Preboot/<uuid>/boot/<96>/...
                DIR* b = opendir((path + "/boot").c_str());
                if (!b) continue;
                while (dirent* f = readdir(b)) {
                    if (std::strlen(f->d_name) != 96) continue;
                    checked = true;
                    has = has || access((path + "/boot/" + f->d_name + "/usr/standalone/firmware/FUD/Ap,TrustedExecutionMonitor.img4").c_str(), F_OK) == 0;
                }
                closedir(b);
            } else {  // /private/preboot/<96>/...
                checked = true;
                has = has || access((path + "/usr/standalone/firmware/FUD/Ap,TrustedExecutionMonitor.img4").c_str(), F_OK) == 0;
            }
        }
        closedir(d);
    };
    scan("/System/Volumes/Preboot", 36);
    if (!has) scan("/private/preboot", 96);
    return has ? 1 : checked ? 0 : 2;
}

// StikDebug's universal protocol (StikJIT INTEGRATION.md, "Implement the universal protocol"),
// exactly as specified there: the command in x16, `brk #0xf00d`, then `ret`; arguments in x0 and
// x1, the answer in x0. The attached debugger (StikDebug's universal.js, or SideInstaller's JIT with
// the Universal script, which its Auto mode picks because these brk words are in the executable)
// steps past the breakpoint and answers. These are the only words of that kind in the app: no
// `brk #0x69` (the legacy protocol) anywhere, so the Auto detection finds Universal alone.
//   JIT26PrepareRegion(address, length): prepares the RX mapping and returns its address.
//   JIT26Detach(): done preparing; the debugger may detach.
extern "C" __attribute__((naked, noinline, used)) void* g2cJIT26PrepareRegion(void*, std::size_t) {
    __asm__("mov x16, #1\n"
            "brk #0xf00d\n"
            "ret\n");
}
extern "C" __attribute__((naked, noinline, used)) void g2cJIT26Detach(void) {
    __asm__("mov x16, #0\n"
            "brk #0xf00d\n"
            "ret\n");
}

// A breakpoint nobody answers would raise SIGTRAP (the guide warns it crashes the process). The
// calls are made only while a debugger is attached (P_TRACED) on a TXM device, and this handler is
// a last guard: it steps over the brk, and the call reports that nobody answered.
volatile sig_atomic_t gBrkTrapped = 0;
void brkHandler(int, siginfo_t*, void* ctx) {
    gBrkTrapped = 1;
    auto* mc = static_cast<ucontext_t*>(ctx)->uc_mcontext;
    mc->__ss.__pc += 4;                                // past the brk
    mc->__ss.__x[0] = 0;                               // "no region"
}

template <class F>
bool guardedCall(F&& f) {
    struct sigaction act = {}, prev = {};
    act.sa_sigaction = brkHandler;
    act.sa_flags = SA_SIGINFO;
    sigemptyset(&act.sa_mask);
    sigaction(SIGTRAP, &act, &prev);
    gBrkTrapped = 0;
    f();
    sigaction(SIGTRAP, &prev, nullptr);
    return !gBrkTrapped;
}

// The process-wide region: a TXM device's pages are prepared once, while the debugger is attached,
// so the same region serves every Machine for the life of the process.
std::mutex gPoolLock;
JitCode gPool;
bool gPoolBusy = false;
std::string gPoolHow;

bool iosAcquire(std::size_t bytes, JitCode& out, std::string& how, std::string& why) {
    std::lock_guard<std::mutex> lock(gPoolLock);
    if (gPool.rx) {
        if (gPoolBusy) {
            why = "the JIT's code memory is in use by another game instance";
            return false;
        }
        gPoolBusy = true;
        out = gPool;
        how = gPoolHow;
        return true;
    }
    // SideInstaller and StikDebug launch the app with the debugger already attached, but give it a
    // moment: CS_DEBUGGED must be set before any breakpoint call (the guide's step 2).
    for (int i = 0; i < 20 && !csDebugged(); i++) usleep(50 * 1000);
    if (!csDebugged()) {
        why = "JIT is not enabled for this app (enable it in SideInstaller: Tools > JIT, or StikDebug)";
        return false;
    }
    // Whether to ask the debugger to prepare the region: on a TXM device always (it must be attached
    // then: SideInstaller and StikDebug's universal script stay attached and answer), and when TXM
    // cannot be told on iOS 26+ only while a debugger is attached. A device without TXM needs only
    // CS_DEBUGGED (the debugger attached once and let go).
    const int txmState = deviceHasTxm();
    const bool attached = traced();
    const bool txm = txmState == 1 || (txmState == 2 && attached);
    if (txmState == 1 && !attached) {
        why = "this device needs the debugger attached to prepare JIT memory (iOS 26 TXM): enable JIT in "
              "SideInstaller (script Auto or Universal) or StikDebug (universal.js)";
        return false;
    }
    void* rx = mmap(nullptr, bytes, PROT_READ | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (rx == MAP_FAILED) {
        why = "could not map executable memory";
        return false;
    }
    if (txm) {
        // One region for the life of the process (the guide: preallocate before detaching), so the
        // debugger answers a single request.
        void* got = nullptr;
        const bool answered = guardedCall([&] { got = g2cJIT26PrepareRegion(rx, bytes); });
        if (!answered || got != rx) {
            munmap(rx, bytes);
            why = answered ? "the debugger did not prepare the JIT memory (choose the Universal script, or Auto)"
                           : "no debugger answered the JIT memory request (choose the Universal script, or Auto)";
            return false;
        }
    }
    vm_address_t rw = 0;
    vm_prot_t cur = 0, max = 0;
    const kern_return_t kr = vm_remap(mach_task_self(), &rw, bytes, 0, VM_FLAGS_ANYWHERE, mach_task_self(),
                                      reinterpret_cast<vm_address_t>(rx), FALSE, &cur, &max, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS || mprotect(reinterpret_cast<void*>(rw), bytes, PROT_READ | PROT_WRITE) != 0) {
        if (kr == KERN_SUCCESS) vm_deallocate(mach_task_self(), rw, bytes);
        munmap(rx, bytes);
        why = "could not make a writable alias of the JIT memory";
        return false;
    }
    if (txm) guardedCall([] { g2cJIT26Detach(); });  // done: the debugger may detach
    JitCode code;
    code.rx = static_cast<std::uint8_t*>(rx);
    code.rw = reinterpret_cast<std::uint8_t*>(rw);
    code.size = bytes;
    code.pooled = true;
    if (!probe(code)) {
        why = "the JIT memory did not run a test function";
        return false;  // (left mapped: never used; `out` stays empty)
    }
    out = code;
    gPool = out;
    gPoolBusy = true;
    gPoolHow = txm ? "dual-mapped, prepared by the debugger (TXM)" : attached ? "dual-mapped, debugger attached" : "dual-mapped, debugged";
    how = gPoolHow;
    return true;
}
#endif

}  // namespace

bool jitAcquireCode(std::size_t bytes, JitCode& out, std::string& how, std::string& why) {
    out = JitCode{};
    bytes = pageRound(bytes);
    bool ok = false;
#if G2C_JIT_IOS_DEVICE
    ok = iosAcquire(bytes, out, how, why);
#elif defined(__APPLE__) && TARGET_OS_SIMULATOR
    why = "the iOS simulator build runs the interpreter";
#elif defined(__APPLE__)
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (p == MAP_FAILED) {
        why = "MAP_JIT was refused (a hardened runtime needs the com.apple.security.cs.allow-jit entitlement)";
    } else {
        out.rx = out.rw = static_cast<std::uint8_t*>(p);
        out.size = bytes;
        how = "MAP_JIT";
        ok = probe(out);
        if (!ok) why = "the JIT memory did not run a test function", munmap(p, bytes), out = JitCode{};
    }
#elif defined(__unix__) || defined(__linux__)
    const char* dual = std::getenv("G2C_JIT_DUAL_MAP");
#if defined(__linux__) && defined(SYS_memfd_create)
    if (dual && dual[0] == '1') {
        // Two views of one memfd (RX and RW), as on iOS: tests the JIT's separate write mapping.
        const int fd = static_cast<int>(syscall(SYS_memfd_create, "g2c-jit", 0));
        if (fd >= 0 && ftruncate(fd, static_cast<off_t>(bytes)) == 0) {
            void* rx = mmap(nullptr, bytes, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
            void* rw = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (rx != MAP_FAILED && rw != MAP_FAILED) {
                out.rx = static_cast<std::uint8_t*>(rx);
                out.rw = static_cast<std::uint8_t*>(rw);
                out.size = bytes;
                how = "dual-mapped (memfd)";
                ok = true;
            }
        }
        if (fd >= 0) close(fd);
        if (!ok) why = "memfd dual mapping failed";
    } else
#endif
    {
        (void)dual;
        void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            why = "the system refused writable and executable memory";
        } else {
            out.rx = out.rw = static_cast<std::uint8_t*>(p);
            out.size = bytes;
            how = "mmap RWX";
            ok = true;
        }
    }
    if (ok && !probe(out)) {
        why = "the JIT memory did not run a test function";
        jitReleaseCode(out);
        ok = false;
    }
#else
    why = "no executable memory on this platform";
#endif
    setStatus(ok ? "arm64 JIT (" + how + ")" : "interpreter: " + why);
    return ok;
}

void jitReleaseCode(JitCode& code) {
    if (!code.rx) return;
#if G2C_JIT_IOS_DEVICE
    if (code.pooled) {
        std::lock_guard<std::mutex> lock(gPoolLock);
        gPoolBusy = false;
        code = JitCode{};
        return;
    }
#endif
#if defined(__unix__) || defined(__APPLE__)
    if (code.rw != code.rx) munmap(code.rw, code.size);
    munmap(code.rx, code.size);
#endif
    code = JitCode{};
}

void jitBeginWrite(const JitCode& code) {
#if defined(__APPLE__) && !TARGET_OS_IPHONE && defined(__aarch64__)
    if (code.rw == code.rx) pthread_jit_write_protect_np(0);
#else
    (void)code;
#endif
}

void jitEndWrite(const JitCode& code, const void* rx, std::size_t n) {
#if defined(__APPLE__) && !TARGET_OS_IPHONE && defined(__aarch64__)
    if (code.rw == code.rx) pthread_jit_write_protect_np(1);
#endif
    flushCode(code, rx, n);
}

std::string jitAcquireStatus() {
    std::lock_guard<std::mutex> lock(gStatusLock);
    return gStatus;
}

}  // namespace g2c
