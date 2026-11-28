// #run,host: compile-time code checked and run with the host's settings (the
// machine the compiler runs on: a 64-bit Linux one for these tests), next to
// plain #run, which sees the target. Cross-compiling (ARM32, RISC-V, AArch64)
// the two differ; compiling for x86-64 Linux they are the same. Everything
// printed compares the values, so the output is the same on every target.
// COMPILE_OUTPUT: host: 64-bit pointers true, Linux true, CPU is a 64-bit one true
// COMPILE_OUTPUT: host: Node takes 16 bytes true, #if chose the 64-bit word_bits true
// COMPILE_OUTPUT: run: sees the target's CPU, OS and pointers true
// COMPILE_OUTPUT: in a procedure body: host pointers 8
#import "Basic";

Node :: struct {
    next: *Node;
    value: s32;
}

// Decided separately for the host's check and for the program.
#if size_of(*void) == 8 {
    word_bits :: () -> int { return 64; }
} else {
    word_bits :: () -> int { return 32; }
}

Settings :: struct {
    cpu: CPU_Tag;
    os: Operating_System_Tag;
    pointer_size: int;
    node_size: s64;
    word: int;
    name: string;
    sizes: [3]u8;
}

settings :: () -> Settings {
    s: Settings;
    s.cpu = CPU;
    s.os = OS;
    s.pointer_size = size_of(*void);
    s.node_size = size_of(Node);
    s.word = word_bits();
    s.name = tprint("% bytes", size_of(*void));
    s.sizes = .[size_of(*u8), size_of([]int), size_of(string)];
    return s;
}

HOST :: #run,host settings();
RUN :: #run settings();

HOST_POINTER :: #run,host size_of(*void);  // a constant: array sizes, #if, ...
HOST_OS :: #run,host OS;
HOST_WORD :: #run,host cast(u8) word_bits();
HOST_NAME :: #run,host tprint("%-%", CPU, OS);
HOST_FLOAT :: #run,host cast(float) size_of(*void) / 2;

#run,host {
    print("host: 64-bit pointers %, Linux %, CPU is a 64-bit one %\n",
          size_of(*void) == 8, OS == .LINUX, CPU == .X64 || CPU == .ARM64);
    print("host: Node takes 16 bytes %, #if chose the 64-bit word_bits %\n", size_of(Node) == 16, word_bits() == 64);
}
#run {
    s := settings();
    print("run: sees the target's CPU, OS and pointers %\n",
          s.cpu == CPU && s.os == OS && s.pointer_size == size_of(*void));
}

main :: () {
    // Plain #run computed what the program sees.
    print("#run like the program: %\n",
          RUN.cpu == CPU && RUN.os == OS && RUN.pointer_size == size_of(*void) && RUN.node_size == size_of(Node) &&
          RUN.word == size_of(*void) * 8 && RUN.sizes[0] == size_of(*u8) && RUN.sizes[1] == size_of([]int));
    // #run,host computed the host's.
    print("#run,host like the host: %\n",
          HOST.os == .LINUX && HOST.pointer_size == 8 && HOST.node_size == 16 && HOST.word == 64 &&
          HOST.name == "8 bytes" && HOST.sizes[0] == 8 && HOST.sizes[1] == 16 && HOST.sizes[2] == 16);
    print("the same exactly when the program is 64-bit Linux on the host's CPU: %\n",
          (HOST.cpu == RUN.cpu && HOST.pointer_size == RUN.pointer_size && HOST.os == RUN.os) ==
          (CPU == HOST.cpu && size_of(*void) == 8 && OS == .LINUX));

    buffer: [HOST_POINTER]u8;
    print("constants: % % % % %\n", buffer.count, HOST_OS, HOST_WORD, type_of(HOST_WORD), HOST_FLOAT);
    #if HOST_POINTER == 8  print("#if HOST_POINTER == 8: taken\n");
    print("name has the host's OS: %\n", ends_with(HOST_NAME, "-LINUX"));

    // In a procedure body, as an expression and as a statement.
    x := #run,host size_of(*void) * 2;
    small: u8 = #run,host size_of(Node);
    print("% %\n", x, small);
    #run,host print("in a procedure body: host pointers %\n", size_of(*void));
}

ends_with :: (s: string, suffix: string) -> bool {
    if s.count < suffix.count  return false;
    for 0..suffix.count - 1  if s[s.count - suffix.count + it] != suffix[it]  return false;
    return true;
}
