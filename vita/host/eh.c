/* C++ exceptions of the game (MSVC's tables), after host/eh.c of android-win32-d3d9-host (GPL-3.0), itself after
 * pcrecomp's eh32.c (MIT).
 *
 * The chain at fs:[0] describes the game's own frames; a C++ frame's handler is `mov eax, FuncInfo; jmp
 * __CxxFrameHandler`. A throw is matched against the try blocks around each frame's state, the frames above it are
 * unwound by running their destructor funclets, the catch funclet runs, and the function that owns the try block goes
 * on through the landing pad it set with RECOMP_EH_ENTER. */
#include "shim.h"

#define CXX_EXCEPTION 0xE06D7363u

uint32_t host_exception[2];
#define current_object host_exception[0]
#define current_info host_exception[1]

static uint32_t operand_end(uint32_t handler, uint32_t offset, uint8_t opcode, uint8_t reg)
{
    static const uint8_t sizes[] = {2, 3, 6, 0};
    if (!offset || MEM8(handler + offset) != opcode) return 0;
    uint8_t modrm = MEM8(handler + offset + 1);
    uint32_t size = sizes[modrm >> 6];
    return (modrm & 0x3F) == reg && size ? offset + size : 0;
}

/* The FuncInfo that a C++ frame's handler names, or 0 for another kind of frame. The compiler may put one or two
 * checks of the stack cookie before it. */
static uint32_t function_info(uint32_t handler)
{
    if (handler < 0x10000u || host_import_name(handler)) return 0;
    if (MEM8(handler) != 0xB8) {
        if (MEM32(handler) != 0x0824548Bu) return 0;
        uint32_t offset = operand_end(handler, 4, 0x8D, 0x02);
        for (int i = 0; i < 2; ++i) {
            offset = operand_end(handler, offset, 0x8B, 0x0A);
            if (!offset || MEM8(handler + offset) != 0x33 || MEM8(handler + offset + 1) != 0xC8 ||
                MEM8(handler + offset + 2) != 0xE8) return 0;
            offset += 7;
            if (MEM8(handler + offset) == 0xB8) break;
            if (MEM8(handler + offset) == 0x83 && MEM8(handler + offset + 1) == 0xC0) offset += 3;
        }
        handler += offset;
    }
    if (MEM8(handler) != 0xB8 || (MEM8(handler + 5) != 0xE9 && MEM16(handler + 5) != 0x25FF)) return 0;
    uint32_t info = MEM32(handler + 1);
    return info >= 0x10000u && (MEM32(info) & 0x1FFFFFFFu) - 0x19930520u <= 2 ? info : 0;
}

/* Runs a funclet with the frame pointer of its function; keeps every register but eax. */
static uint32_t call_funclet(uint32_t address, uint32_t frame)
{
    recomp_func_t function = void_resolve(address);
    uint32_t esp = g_esp, ebp = g_ebp, ebx = g_ebx, esi = g_esi, edi = g_edi;
    g_ebp = frame;
    g_esp -= 4;
    MEM32(g_esp) = RECOMP_RETADDR;
    function();
    g_esp = esp; g_ebp = ebp; g_ebx = ebx; g_esi = esi; g_edi = edi;
    return g_eax;
}

static void unwind_to(uint32_t record, uint32_t info, int to)
{
    int state = (int)MEM32(record + 8), count = (int)MEM32(info + 4);
    uint32_t map = MEM32(info + 8);
    while (state != to && state >= 0 && state < count) {
        uint32_t entry = map + 8 * (uint32_t)state, action = MEM32(entry + 4);
        state = (int)MEM32(entry);
        MEM32(record + 8) = (uint32_t)state;
        if (action) call_funclet(action, record + 12);
    }
}

/* The way the thrown object can be taken as `type`, or 0. */
static uint32_t catchable(uint32_t info, uint32_t type)
{
    uint32_t list = MEM32(info + 12);
    for (uint32_t i = 0; i < MEM32(list); ++i) {
        uint32_t way = MEM32(list + 4 + 4 * i), thrown = MEM32(way + 4);
        if (thrown == type || !strcmp((const char *)GPTR(thrown + 8), (const char *)GPTR(type + 8))) return way;
    }
    return 0;
}

static void bind_object(uint32_t handler, uint32_t way, uint32_t object, uint32_t frame)
{
    uint32_t place = MEM32(handler + 8);
    if (!MEM32(handler + 4) || !place || !way) return;      /* catch (...), or no variable */
    uint32_t to = frame + place, from = object + MEM32(way + 8), copy = MEM32(way + 24);
    if (MEM32(handler) & 8) MEM32(to) = from;               /* by reference */
    else if ((MEM32(way) & 1) || !copy) memmove(GPTR(to), GPTR(from), MEM32(way + 20));
    else {
        uint32_t esp = g_esp;
        g_ecx = to;
        g_esp -= 4;
        MEM32(g_esp) = from;
        call_funclet(copy, g_ebp);
        g_esp = esp;
    }
}

const char *guest_exception_type(uint32_t info)
{
    uint32_t list = info ? MEM32(info + 12) : 0, way = list ? MEM32(list + 4) : 0, type = way ? MEM32(way + 4) : 0;
    return type ? (const char *)GPTR(type + 8) : "?";
}

void guest_throw(uint32_t object, uint32_t info)
{
    if (!info) { object = current_object; info = current_info; }      /* throw; */
    if (!info) void_lift_trap(0, "throw without an exception");
    uint32_t top = MEM32(g_fs_base);
    for (uint32_t record = top; record != 0xFFFFFFFFu && record; record = MEM32(record)) {
        uint32_t function = function_info(MEM32(record + 4));
        if (!function) continue;
        int state = (int)MEM32(record + 8);
        for (uint32_t t = 0; t < MEM32(function + 12); ++t) {
            uint32_t block = MEM32(function + 16) + 20 * t;
            int low = (int)MEM32(block), high = (int)MEM32(block + 4);
            if (state < low || state > high) continue;
            for (uint32_t c = 0; c < MEM32(block + 12); ++c) {
                uint32_t handler = MEM32(block + 16) + 16 * c, type = MEM32(handler + 4);
                uint32_t way = type ? catchable(info, type) : 0;
                if (type && !way) continue;
                for (uint32_t r = top; r != record; r = MEM32(r)) {
                    uint32_t f = function_info(MEM32(r + 4));
                    if (f) unwind_to(r, f, -1);
                }
                unwind_to(record, function, low);
                MEM32(g_fs_base) = record;
                MEM32(record + 8) = (uint32_t)(high + 1);
                uint32_t frame = record + 12, object_before = current_object, info_before = current_info;
                bind_object(handler, way, object, frame);
                current_object = object; current_info = info;
                uint32_t resume = call_funclet(MEM32(handler + 12), frame);
                current_object = object_before; current_info = info_before;
                for (recomp_ehframe_t *f = host_eh_frames(); f; f = f->prev) {
                    if (f->entry_esp != frame + 4) continue;
                    host_eh_set(f);
                    g_ebp = frame;
                    g_esp = MEM32(frame - 0x10);
                    g_eax = resume;
                    f->resume = resume;
                    host_longjmp(f->jb);
                }
                host_log("exception caught at frame %08X, but no lifted function owns it (goes on at %08X)\n",
                         (unsigned)frame, (unsigned)resume);
                void_lift_trap(resume, "catch without an owner");
            }
        }
    }
}

RAW_(_CxxThrowException)
{
    uint32_t object = ARG(0), info = ARG(1);
    guest_throw(object, info);
    host_log("nobody catches an exception of type %s\n", guest_exception_type(info));
    void_lift_trap(0, "uncaught C++ exception");
}

WINAPI_(RaiseException, 4)
{
    uint32_t code = ARG(0);
    if (code == 0x406D1388u) return 0;     /* a thread's name, for a debugger */
    if (code == CXX_EXCEPTION && ARG(2) >= 3) guest_throw(MEM32(ARG(3) + 4), MEM32(ARG(3) + 8));
    host_log("RaiseException %08X\n", (unsigned)code);
    void_lift_trap(0, "exception without a handler");
}

/* ---- setjmp and longjmp. The physics code uses them to give up on a shape, always inside one thread and without C++
 * frames in between. A lifted caller sets the pad that host_setjmp returns (guest_setjmp.h). */
static struct { uint32_t buffer, ebx, ebp, esi, edi, esp, fs0; int fp_top; recomp_ehframe_t *frames; jmp_buf pad; } pads[8];

void *host_setjmp(uint32_t buffer)
{
    unsigned i = 0;
    static unsigned next;
    while (i < 8 && pads[i].buffer != buffer) ++i;
    if (i == 8) i = next++ % 8;
    pads[i].buffer = buffer;
    pads[i].ebx = g_ebx; pads[i].ebp = g_ebp; pads[i].esi = g_esi; pads[i].edi = g_edi; pads[i].esp = g_esp;
    pads[i].fs0 = MEM32(g_fs_base);
    pads[i].fp_top = g_fp_top;
    pads[i].frames = host_eh_frames();
    g_eax = 0;
    return &pads[i].pad;
}

RAW_(longjmp)
{
    uint32_t buffer = ARG(0), value = ARG(1);
    for (unsigned i = 0; i < 8; ++i) {
        if (pads[i].buffer != buffer) continue;
        g_ebx = pads[i].ebx; g_ebp = pads[i].ebp; g_esi = pads[i].esi; g_edi = pads[i].edi; g_esp = pads[i].esp;
        MEM32(g_fs_base) = pads[i].fs0;
        g_fp_top = pads[i].fp_top;
        g_eax = value ? value : 1;
        host_eh_set(pads[i].frames);
        host_longjmp(pads[i].pad);
    }
    void_lift_trap(0, "longjmp without setjmp");
}

/* Only Windows calls the frame handlers; guest_throw reads their tables. */
#define HANDLER(name) RAW_(name) { void_lift_trap(0, #name " called"); }
HANDLER(__CxxFrameHandler3)
HANDLER(__CxxFrameHandler)
HANDLER(_except_handler4_common)
HANDLER(_except_handler3)
HANDLER(_except1)
HANDLER(__CppXcptFilter)
HANDLER(_XcptFilter)
HANDLER(RtlUnwind)
