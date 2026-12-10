# PCY — Custom LLVM IR Optimizer

**PCY** is the core intermediate representation (IR) optimization engine built for the **PRCYTERAS (C+ / PTS)** programming language.
### ⬇️ [Download the Setup Wizard Directly (PCY 1.0)](https://github.com/PRCYTERAS/PCY-PTS-optimizer/releases/download/PCYv1.0/PCY-Setup.exe)
> *download and install the setup wizard with a single click*

### What Does PCY Do?
Before standard LLVM backend passes (`-O3`, Polly, Full LTO, PGO) run, PCY analyzes and simplifies the generated LLVM IR using high-level semantic knowledge of the **C+** language:
- **Semantic IR Simplification:** Eliminates redundant runtime calls, box allocations, and unnecessary memory operations.
- **High-Performance Optimization:** Boosts execution speed significantly beyond standard LLVM `-O3` passes.
- **Zero External Dependencies:** Written in clean, header-only C++ (`pcy_optimizer.hpp`) for fast integration into LLVM-based compilers.

### Related Project
- **PRCYTERAS (C+ / PTS) Programming Language:** [GitHub Repository](https://github.com/PRCYTERAS/PRCYTERAS-programming-language)

### Contact
- **Email:** PRCYTERAS@proton.me
