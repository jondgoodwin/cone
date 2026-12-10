# Contributing to Cone

Thank you for your interest in contributing to Cone! There are many ways to contribute and we appreciate all of them.

Here is an incomplete list of possibilities:

- **Language & Compiler**:  Find bugs, fix bugs, suggest designs, or implement designed features.
- **Tools**:  Editor/IDE plug-ins, installation scripts, Congo build tool, package management, playground, linter, etc.
- **Package Libraries**:  Types (e.g., math libraries, collections, ...), memory regions, concurrency, I/O, etc.
- **Documentation**:  Cone home page, reference documentation, etc. (including art design on layout, logos, etc.)

We want mutually-beneficial contributions: 
those that match your enthusiasm and skills to what will best fulfill Cone's vision for the future.
The only way to sort that out is by building a relationship with you, where we get to know each other
and decide together a mutually-enjoyable contribution plan, step-by-step.

The best way to get started is:

- Learn more about Cone from the https://cone.jondgoodwin.com website. 
  Here you will find:

  - Summary pages describing its goals and key features.
  - A detailed reference guide to the language.
  - A playground you can use to learn Cone by doing, without having to install the compiler on your machine.
  - A blog whose posts provide helpful context on the rationale behind many of Cone's more intriguing features,
    as well as architectural design decisions for the compiler.
  
- Join the Cone community on Discord (see the link on the Cone homepage).
  Here you can ask questions, suggest improvements, build relationships, and explore ideas on where to contribute.
  
If you find bugs or have suggestions for improvement, 
we encourage you to create new Github issues followed later by Pull Requests (PRs).
The Discord server is the best place for questions, discussions, and building relationships and synergy.

## Sanitizer build

`cmake -DCONE_SANITIZE=address ...` builds `conec` with `-fsanitize=address -fno-omit-frame-pointer`. It works on Linux with clang only; any other combination fails at configure time. Without the option nothing changes. Use it to memory-check parser changes:

	CC=clang CXX=clang++ cmake -S . -B build/asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCONE_SANITIZE=address
	cmake --build build/asan
	ASAN_OPTIONS=detect_leaks=0 python test/run.py meta lexical
