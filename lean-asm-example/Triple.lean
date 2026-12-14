/-
  A tiny version of what verified-garbage does, end to end:

    PART 1  CPU model   what our (tiny) x86-64 instructions do
    PART 2  Spec        what the function SHOULD compute
    PART 3  Assembly    the instructions, written in Lean
    PART 4  Proof       running the assembly always gives the spec's answer
    PART 5  Emit        print the assembly as a real .s file

  The function: triple(x) = 3 * x, on 64-bit numbers.
-/

/-! ## PART 1: CPU model (in the repo: `TCB/X86_64/Isa.lean`) -/

/-- The registers our tiny CPU has. -/
inductive Reg
  | rax  -- return value
  | rdi  -- first argument
  deriving Repr

/-- The CPU's state: the value in each register. -/
structure State where
  rax : BitVec 64
  rdi : BitVec 64

def State.get (s : State) : Reg → BitVec 64
  | .rax => s.rax
  | .rdi => s.rdi

def State.set (s : State) : Reg → BitVec 64 → State
  | .rax, v => { s with rax := v }
  | .rdi, v => { s with rdi := v }

/-- The instructions our tiny CPU has. Each one is a VALUE, like a number. -/
inductive Instr
  | mov (dst src : Reg)  -- mov dst, src   (dst := src)
  | add (dst src : Reg)  -- add dst, src   (dst := dst + src, wrapping at 2^64)
  | shl (dst : Reg) (n : Nat)  -- shl dst, n   (dst := dst << n)
  deriving Repr

/-- What one instruction does to the CPU state. -/
def step (s : State) : Instr → State
  | .mov d r => s.set d (s.get r)
  | .add d r => s.set d (s.get d + s.get r)
  | .shl d n => s.set d (s.get d <<< n)

/-- Run a whole program: one instruction after another, in order. -/
def run (s : State) (prog : List Instr) : State :=
  prog.foldl step s

/-! ## PART 2: Spec (in the repo: `Spec/<Alg>.lean`) -/

/-- What the function should compute. No registers, no instructions. -/
def spec (x : BitVec 64) : BitVec 64 := 3 * x

/-! ## PART 3: Assembly, written in Lean (in the repo: `Impl/<Alg>/X86_64/...`) -/

/-- triple(x): x arrives in rdi, the answer goes in rax.
      mov rax, rdi    ; rax = x
      add rax, rax    ; rax = 2x
      add rax, rdi    ; rax = 3x                                   -/
def triple : List Instr :=
  [.mov .rax .rdi,
   .add .rax .rax,
   .add .rax .rdi]

/-! ## PART 4: Proof (in the repo: `Proof/<Alg>/...`) -/

/-- THE THEOREM: for EVERY 64-bit input x (all 2^64 of them), and whatever
    garbage was in rax before, running `triple` leaves spec(x) in rax. -/
theorem triple_correct (x junk : BitVec 64) :
    (run { rax := junk, rdi := x } triple).rax = spec x := by
  -- Step 1: run the program symbolically, instruction by instruction.
  simp only [run, triple, List.foldl, step, State.get, State.set]
  -- Now the goal is:  x + x + x = 3 * x  (as 64-bit wrapping arithmetic).
  -- Step 2: let Lean's arithmetic decision procedure finish it.
  simp only [spec]
  bv_omega

/-! A WRONG implementation: forgot the last add, so it computes 2x. -/
def tripleBuggy : List Instr :=
  [.mov .rax .rdi,
   .add .rax .rax]

-- Uncomment this and Lean REJECTS it: no proof can exist, because it's false.
-- theorem tripleBuggy_correct (x junk : BitVec 64) :
--     (run { rax := junk, rdi := x } tripleBuggy).rax = spec x := by
--   simp only [run, tripleBuggy, List.foldl, step, State.get, State.set, spec]
--   bv_omega

/-! A FASTER implementation, same spec, different instructions. -/
def tripleShl : List Instr :=
  [.mov .rax .rdi,
   .shl .rax 1,     -- rax = 2x
   .add .rax .rdi]  -- rax = 3x

theorem tripleShl_correct (x junk : BitVec 64) :
    (run { rax := junk, rdi := x } tripleShl).rax = spec x := by
  simp only [run, tripleShl, List.foldl, step, State.get, State.set, spec]
  bv_omega

/-! ## PART 3b: Paste-style assembly. Teach Lean to read `mov rax, rdi` as an `Instr`.
    (After this, `rax` is a keyword, so the theorem below writes the state as ⟨rax, rdi⟩.) -/
declare_syntax_cat reg
syntax "rax" : reg
syntax "rdi" : reg
declare_syntax_cat instr
syntax "mov " reg ", " reg : instr
syntax "add " reg ", " reg : instr
syntax "shl " reg ", " num : instr
syntax "asm[" instr* "]" : term

open Lean in
def regTerm : TSyntax `reg → MacroM Term
  | `(reg| rax) => `(Reg.rax)
  | `(reg| rdi) => `(Reg.rdi)
  | _ => Macro.throwUnsupported

open Lean in
macro_rules
  | `(asm[ $is* ]) => do
      let items ← is.mapM fun i => match i with
        | `(instr| mov $d:reg, $s:reg) => do `(Instr.mov $(← regTerm d) $(← regTerm s))
        | `(instr| add $d:reg, $s:reg) => do `(Instr.add $(← regTerm d) $(← regTerm s))
        | `(instr| shl $d:reg, $n:num) => do `(Instr.shl $(← regTerm d) $n)
        | _ => Macro.throwUnsupported
      `([$items,*])

def triple2 : List Instr := asm[
  mov rax, rdi
  add rax, rax
  add rax, rdi
]

example : triple2 = triple := rfl

theorem triple2_correct (x junk : BitVec 64) :
    (run ⟨junk, x⟩ triple2).1 = spec x := by
  simp only [run, triple2, List.foldl, step, State.get, State.set, spec]
  bv_omega

/-! ## PART 5: Emit (in the repo: `Emit.lean`) -/

def Reg.toAsm : Reg → String
  | .rax => "rax"
  | .rdi => "rdi"

def Instr.toAsm : Instr → String
  | .mov d r => s!"mov {d.toAsm}, {r.toAsm}"
  | .add d r => s!"add {d.toAsm}, {r.toAsm}"
  | .shl d n => s!"shl {d.toAsm}, {n}"

/-- Print a program as a real assembly file, callable from C as `name(x)`. -/
def emit (name : String) (prog : List Instr) : String :=
  let body := prog.map (fun i => "\t" ++ i.toAsm)
  String.intercalate "\n"
    ([".intel_syntax noprefix", s!".globl {name}", s!"{name}:"] ++ body ++ ["\tret", ".section .note.GNU-stack,\"\",@progbits", ""])

def main : IO Unit := do
  IO.FS.writeFile "triple.s" (emit "triple" triple)
  IO.println (emit "triple" triple)
