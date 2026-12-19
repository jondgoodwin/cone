cmake_minimum_required(VERSION 2.8)
project(conec)

# genllto.cpp is the one C++ file (LLVM's ThinLTO has no C API in the static
# libraries); LLVM's headers need C++17
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# LLVM's package version check matches major.minor, so name both.
find_package(LLVM 23.1 REQUIRED CONFIG)

message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION}")
message(STATUS "Using LLVMConfig.cmake in: ${LLVM_DIR}")

include_directories(${LLVM_INCLUDE_DIRS})
add_definitions(${LLVM_DEFINITIONS})

include_directories(
    "${CMAKE_SOURCE_DIR}/compiler/c/"
)

set(LLVM_LINK_COMPONENTS
		Analysis
		BitReader
		BitWriter
		Core
		InstCombine
		LTO
		MC
		MCDisassembler
		Object
		Passes
		ScalarOpts
		Support
		Target
		TransformUtils
		native
		nativecodegen
		AsmPrinter
		# Link every target backend included in the installed LLVM build.
		AllTargetsCodeGens
		AllTargetsAsmParsers
		AllTargetsDescs
		AllTargetsDisassemblers
		AllTargetsInfos
		)

llvm_map_components_to_libnames(llvm_libs support core irreader ${LLVM_LINK_COMPONENTS})

# Debian/Ubuntu's LLVM is built with Polly as a static extension but ships no
# libPolly.a, yet LLVMExtensions,
# which LTO needs, calls into it. A static link then stops on a missing
# libPolly.a, or on an undefined getPollyPluginInfo. Where the archive is
# missing, link the shared libLLVM instead; every other LLVM (Windows, a
# complete static install) links statically as before.
set(conec_llvm_link ${llvm_libs})
if(TARGET Polly)
	foreach(polly_cfg "" _RELEASE _DEBUG _RELWITHDEBINFO _MINSIZEREL)
		get_target_property(polly_location Polly IMPORTED_LOCATION${polly_cfg})
		if(polly_location)
			break()
		endif()
	endforeach()
	if((NOT polly_location OR NOT EXISTS "${polly_location}") AND TARGET LLVM)
		message(STATUS "No Polly archive in this LLVM: linking the shared libLLVM")
		set(conec_llvm_link LLVM m)
	endif()
endif()


# The text behind 'conec --explain N': built into conec from the Markdown files
# in compiler/c/doc/diagnostics/explain (the Visual Studio project runs the same script)
file(GLOB CONE_EXPLAIN_MD CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/compiler/c/doc/diagnostics/explain/*.md)
set(CONE_EXPLAIN_C ${CMAKE_BINARY_DIR}/explaintexts.c)
add_custom_command(
	OUTPUT ${CONE_EXPLAIN_C}
	COMMAND ${CMAKE_COMMAND} -DERROR_H=${CMAKE_SOURCE_DIR}/compiler/c/shared/error.h
		-DEXPLAIN_DIR=${CMAKE_SOURCE_DIR}/compiler/c/doc/diagnostics/explain
		-DOUT=${CONE_EXPLAIN_C} -P ${CMAKE_SOURCE_DIR}/tools/explain_gen.cmake
	DEPENDS ${CMAKE_SOURCE_DIR}/tools/explain_gen.cmake ${CMAKE_SOURCE_DIR}/compiler/c/shared/error.h ${CONE_EXPLAIN_MD}
	COMMENT "Generating the --explain texts"
	VERBATIM
)

add_executable(conec
	compiler/c/conec.c
	${CONE_EXPLAIN_C}
	compiler/c/coneopts.c

	compiler/c/shared/error.c
	compiler/c/shared/fileio.c
	compiler/c/shared/memory.c
	compiler/c/shared/options.c
	compiler/c/shared/timer.c
	compiler/c/shared/utf8.c

	compiler/c/ir/checktree.c
	compiler/c/ir/byvalue.c
	compiler/c/ir/trustreport.c
	compiler/c/ir/clone.c
	compiler/c/ir/dclinfo.c
	compiler/c/ir/dclspan.c
	compiler/c/ir/export.c
	compiler/c/ir/incfile.c
	compiler/c/ir/flow.c
	compiler/c/ir/flowdrop.c
	compiler/c/ir/flowloan.c
	compiler/c/ir/flowpath.c
	compiler/c/ir/shapeinfer.c
	compiler/c/ir/reshape.c
	compiler/c/ir/iexp.c
	compiler/c/ir/inode.c
	compiler/c/ir/instype.c
	compiler/c/ir/itype.c
	compiler/c/ir/name.c
	compiler/c/ir/namespace.c
	compiler/c/ir/nametbl.c
	compiler/c/ir/nodelist.c
	compiler/c/ir/nodes.c
	compiler/c/ir/typetbl.c

	compiler/c/ir/stmt/aliasdcl.c
	compiler/c/ir/stmt/break.c
	compiler/c/ir/stmt/const.c
	compiler/c/ir/stmt/continue.c
	compiler/c/ir/stmt/fielddcl.c
	compiler/c/ir/stmt/fnbody.c
	compiler/c/ir/stmt/fndcl.c
	compiler/c/ir/stmt/fold.c
	compiler/c/ir/stmt/import.c
	compiler/c/ir/stmt/intrinsic.c
	compiler/c/ir/stmt/module.c
	compiler/c/ir/stmt/modtrait.c
	compiler/c/ir/stmt/program.c
	compiler/c/ir/stmt/return.c
	compiler/c/ir/stmt/swap.c
	compiler/c/ir/stmt/vardcl.c

	compiler/c/ir/exp/allocate.c
	compiler/c/ir/exp/arraylit.c
	compiler/c/ir/exp/assign.c
	compiler/c/ir/exp/await.c
	compiler/c/ir/exp/closure.c
	compiler/c/ir/exp/block.c
	compiler/c/ir/exp/borrow.c
	compiler/c/ir/exp/cast.c
	compiler/c/ir/exp/contents.c
	compiler/c/ir/exp/debugfn.c
	compiler/c/ir/exp/deref.c
	compiler/c/ir/exp/destruct.c
	compiler/c/ir/exp/each.c
	compiler/c/ir/exp/pareach.c
	compiler/c/ir/exp/propagate.c
	compiler/c/ir/exp/discard.c
	compiler/c/ir/exp/fncall.c
	compiler/c/ir/exp/if.c
	compiler/c/ir/exp/literal.c
	compiler/c/ir/exp/logic.c
	compiler/c/ir/exp/namedval.c
	compiler/c/ir/exp/nameuse.c
	compiler/c/ir/exp/narrow.c
	compiler/c/ir/exp/sizeof.c
	compiler/c/ir/exp/typelit.c
	compiler/c/ir/exp/vtuple.c
	compiler/c/ir/exp/yield.c

	compiler/c/ir/types/actor.c
	compiler/c/ir/types/array.c
	compiler/c/ir/types/arrayref.c
	compiler/c/ir/types/enum.c
	compiler/c/ir/types/fnsig.c
	compiler/c/ir/types/lifetime.c
	compiler/c/ir/types/number.c
	compiler/c/ir/types/permission.c
	compiler/c/ir/types/pointer.c
	compiler/c/ir/types/reference.c
	compiler/c/ir/types/region.c
	compiler/c/ir/types/struct.c
	compiler/c/ir/types/ttuple.c
	compiler/c/ir/types/vector.c
	compiler/c/ir/types/void.c

	compiler/c/ir/meta/macro.c
	compiler/c/ir/meta/genvardcl.c
	compiler/c/ir/meta/fields.c
	compiler/c/ir/meta/generic.c

	compiler/c/corelib/corelib.c
	compiler/c/corelib/corenumber.c

	compiler/c/parser/lexer.c
	compiler/c/parser/parseactor.c
	compiler/c/parser/parsegen.c
	compiler/c/parser/parsemod.c
	compiler/c/parser/parsebuild.c
	compiler/c/parser/parsefnflow.c
	compiler/c/parser/parseexpr.c
	compiler/c/parser/parsetype.c
	compiler/c/parser/parsehelper.c
	compiler/c/parser/parsemeta.c

	compiler/c/genllvm/genllvm.c
	compiler/c/genllvm/genlstmt.c
	compiler/c/genllvm/genlexpr.c
	compiler/c/genllvm/genlalloc.c
	compiler/c/genllvm/genlawait.c
	compiler/c/genllvm/genlpar.c
	compiler/c/genllvm/genlyield.c
	compiler/c/genllvm/genltype.c
	compiler/c/genllvm/genlcabi.c
	compiler/c/genllvm/genlaggcopy.c
	compiler/c/genllvm/genlgpu.c
	compiler/c/genllvm/genlgpusync.c
	compiler/c/genllvm/genlvector.c
	compiler/c/genllvm/genllto.cpp
)

target_link_libraries(conec ${conec_llvm_link})

# The test runner counts this file as a compiler source (R1.1), so a change to
# it relinks conec, even one that only changes conestd
set_property(TARGET conec APPEND PROPERTY LINK_DEPENDS ${CMAKE_SOURCE_DIR}/CMakeLists.txt)

# On Windows the manifest makes UTF-8 the process's code page, so that
# conec's arguments, environment and file names arrive, and are opened, in
# the UTF-8 it holds paths in (compiler/c/doc/compiler/architecture.md,
# "Paths are UTF-8")
if(WIN32)
	target_sources(conec PRIVATE compiler/c/conec.manifest)
	# LLVM's optimiser recurses along a long chain of dependent operations;
	# a straight-line function of ~300 calls overflowed the default 1 MB
	# stack in a release compile (llvmc's symbols test, Bug 16). Linux's
	# main thread already has 8 MB.
	if(MSVC)
		target_link_options(conec PRIVATE /STACK:16777216)
	endif()
endif()

# Sanitizer build: -DCONE_SANITIZE=address builds conec with AddressSanitizer
# (Linux and clang only). conec uses plain malloc, so ASan interposes cleanly.
set(CONE_SANITIZE "" CACHE STRING "Sanitizer for conec: address, or empty for none")
if(CONE_SANITIZE STREQUAL "address")
	if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
		message(FATAL_ERROR "CONE_SANITIZE=address is supported on Linux with clang only")
	endif()
	target_compile_options(conec PRIVATE -fsanitize=address -fno-omit-frame-pointer)
	target_link_options(conec PRIVATE -fsanitize=address)
elseif(NOT CONE_SANITIZE STREQUAL "")
	message(FATAL_ERROR "CONE_SANITIZE must be 'address' or empty, not '${CONE_SANITIZE}'")
endif()

# The fallback packages folder, where core and stdio are: this repository's
# own. conec first takes the CONE_PACKAGES environment variable, then the
# nearest packages folder at or above its own executable's folder (which, from
# build/<config>/, is this same one); this is used only when both are absent.
target_compile_definitions(conec PRIVATE CONE_PACKAGES_DIR="${CMAKE_SOURCE_DIR}/packages/")

# conestd, the runtime every program links. Its Cone files are one module,
# which the conec built above compiles into one object; mainthread.c is a
# piece Cone cannot say (it records the starting thread before 'main'), and
# heapregion.c another (the heap's region, a static object of function
# addresses), and cnames.c a third (the C library's stdin, stdout and stderr,
# errno and the numbers that differ by C library, which Cone cannot name), and oscalls.c a fourth
# (the futex and the other system calls sync and thread need on Linux, which
# Cone cannot call; empty on Windows), and console.c a fifth (the console's lock,
# terminal test and write, in each system's own calls), and backtrace.c a sixth (the stack
# at a panic, when CONE_BACKTRACE asks for it), and threadexit.c a seventh (the one slot whose callback
# runs a thread's exit functions, which the buffer pool registers with). All go into the one library. The object also holds what it uses of core and
# libc, so it is rebuilt when they change.
set(CONESTD_CONE
	${CMAKE_SOURCE_DIR}/packages/conestd/conestd.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/barrier.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/floatfmt.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/floattables.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/hash.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math32aeg.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math32exp.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math32hyp.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math32inv.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math32pow.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math32trig.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math64.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math64exp.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math64hyp.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math64inv.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/math64tables.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/mathfma.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/panic.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/rawblocks.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/roots.cone
	${CMAKE_SOURCE_DIR}/packages/conestd/stdio.cone
)
set(CONESTD_OBJDIR ${CMAKE_BINARY_DIR}/conestd-cone)
set(CONESTD_OBJ ${CONESTD_OBJDIR}/conestd${CMAKE_C_OUTPUT_EXTENSION})
add_custom_command(
	OUTPUT ${CONESTD_OBJ}
	COMMAND ${CMAKE_COMMAND} -E make_directory ${CONESTD_OBJDIR}
	COMMAND $<TARGET_FILE:conec> --output=${CONESTD_OBJDIR} ${CMAKE_SOURCE_DIR}/packages/conestd/conestd.cone
	DEPENDS conec ${CONESTD_CONE}
		${CMAKE_SOURCE_DIR}/packages/core/src/core.cone
		${CMAKE_SOURCE_DIR}/packages/libc/src/libc.cone
	COMMENT "Compiling conestd's Cone source"
	VERBATIM
)
add_library(conestd STATIC
	packages/conestd/mainthread.c
	packages/conestd/heapregion.c
	packages/conestd/cnames.c
	packages/conestd/oscalls.c
	packages/conestd/console.c
	packages/conestd/backtrace.c
	packages/conestd/threadexit.c
	${CONESTD_OBJ}
)

# The Cone Congo (tools/congo/src), built with the conec above and no Python:
# one CMake build gives conec and congo (congo.exe, beside conec). The script
# is a bootstrap with its own table of Congo's packages (see it). It links with
# Microsoft's link.exe on Windows and with the C compiler driver elsewhere.
# -DCONE_CONGO=OFF skips it.
option(CONE_CONGO "Build the Cone Congo with CMake alone" ON)
if(CONE_CONGO)
	if(WIN32)
		set(CONGO_LINKER ${CMAKE_LINKER})
	else()
		set(CONGO_LINKER ${CMAKE_C_COMPILER})
	endif()
	set(CONGO_EXE ${CMAKE_BINARY_DIR}/congo${CMAKE_EXECUTABLE_SUFFIX})
	file(GLOB CONGO_CONE_SOURCES ${CMAKE_SOURCE_DIR}/tools/congo/src/*.cone ${CMAKE_SOURCE_DIR}/packages/*/src/*.cone)
	add_custom_command(
		OUTPUT ${CONGO_EXE}
		COMMAND ${CMAKE_COMMAND} -DCONEC=$<TARGET_FILE:conec> -DCONESTD=$<TARGET_FILE:conestd>
			-DREPO=${CMAKE_SOURCE_DIR} -DOUT=${CMAKE_BINARY_DIR}/congo-cone -DEXE=${CONGO_EXE}
			-DLINKER=${CONGO_LINKER} -P ${CMAKE_SOURCE_DIR}/tools/congo/bootstrap.cmake
		DEPENDS conec conestd ${CONGO_CONE_SOURCES} ${CMAKE_SOURCE_DIR}/tools/congo/bootstrap.cmake
		COMMENT "Building the Cone Congo"
		VERBATIM
	)
	add_custom_target(cone-congo ALL DEPENDS ${CONGO_EXE})
endif()
