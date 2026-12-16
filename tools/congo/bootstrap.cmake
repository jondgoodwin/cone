# Builds the Cone Congo (tools/congo/src) with CMake alone: no Python, no
# Congo. Run by the 'cone-congo' target of the repository's CMakeLists.txt as
#   cmake -DCONEC=.. -DCONESTD=.. -DREPO=.. -DOUT=.. -DEXE=.. -DLINKER=.. -P bootstrap.cmake
# It does what 'congo build' does for Congo's own package and the packages it
# imports: writes each package's build description, compiles the packages one
# at a time in dependency order with the conec given, and links the objects with
# conestd. It is a bootstrap, so it keeps its own table of packages: when Congo
# imports a new package, or an imported package imports another or gains a
# source file, add it here (tools/congo/test_congo.py's Bootstrap test fails
# when the table is out of date).
#
# Each row: <package> <imports, ',' between> <source files after <package>.cone, ',' between> <link libraries>
cmake_minimum_required(VERSION 3.20)

set(PKGS
	"libc||"
	"core|libc|"
	"stdio||"
	"trace||"
	"collections|libc,trace|"
	"posix|core,libc|"
	"time|libc|"
	"sync|libc,time,trace|"
	"bufpool|libc,sync,trace|"
	"iobuf|libc,sync,bufpool,trace|"
	"path|collections|"
	"ioerror||"
	"env|libc,posix,collections,sync,path|"
	"fs|libc,posix,collections,iobuf,path,sync,time,ioerror,env|"
	"thread|libc,sync,time|"
	"process|libc,posix,collections,path,env,time,thread,ioerror,iobuf,stdio|"
	"toml|collections|writer"
	"textdiff|collections|"
	"json|collections|decimal,number,reader,serialize,writer"
	"cryptohash||hmac,kdf,md5,sha1,sha256,sha3,sha512"
	"unicode|collections|graphemes,normalize,unicodetables"
	"locale||localetables"
	"format|collections,unicode,locale|"
)
# What the Windows link adds: sync's WaitOnAddress, env's shell32
set(WINLIBS synchronization.lib shell32.lib)

# The congo package: its files (the root first), and what it imports directly
set(CONGO_IMPORTS stdio collections libc fs path env process thread time toml textdiff json cryptohash format)
file(GLOB CONGO_SRC RELATIVE ${REPO}/tools/congo/src ${REPO}/tools/congo/src/*.cone)
list(REMOVE_ITEM CONGO_SRC congo.cone)
list(PREPEND CONGO_SRC congo.cone)

if(CMAKE_HOST_WIN32)
	set(OBJ .obj)
else()
	set(OBJ .o)
endif()

file(MAKE_DIRECTORY ${OUT})

# A table row's three fields (an empty field is an empty string)
function(split row name imps more)
	string(REGEX REPLACE "^([^|]*)\\|([^|]*)\\|(.*)$" "\\1" n "${row}")
	string(REGEX REPLACE "^([^|]*)\\|([^|]*)\\|(.*)$" "\\2" i "${row}")
	string(REGEX REPLACE "^([^|]*)\\|([^|]*)\\|(.*)$" "\\3" m "${row}")
	string(REPLACE "," ";" i "${i}")
	string(REPLACE "," ";" m "${m}")
	set(${name} "${n}" PARENT_SCOPE)
	set(${imps} "${i}" PARENT_SCOPE)
	set(${more} "${m}" PARENT_SCOPE)
endfunction()

# the include file of a package is ${OUT}/<pkg>.cone, once it is compiled
function(closure pkg result)
	set(seen "")
	set(todo ${pkg})
	while(todo)
		list(POP_FRONT todo p)
		foreach(row IN LISTS PKGS)
			split("${row}" n imps more)
			if(n STREQUAL p)
				foreach(i IN LISTS imps)
					if(NOT i IN_LIST seen)
						list(APPEND seen ${i})
						list(APPEND todo ${i})
					endif()
				endforeach()
			endif()
		endforeach()
	endwhile()
	set(${result} "${seen}" PARENT_SCOPE)
endfunction()

function(describe name output files direct deps)
	set(text "// The build description of ${name}, written by the CMake bootstrap for conec.\n\nbuild: debug\noutput: ${output}\n\n")
	foreach(d IN LISTS deps)
		string(APPEND text "import ${d}: \"${OUT}/${d}.cone\"\n")
	endforeach()
	string(APPEND text "\n${name}: {\n")
	foreach(f IN LISTS files)
		string(APPEND text "    \"${f}\"\n")
	endforeach()
	foreach(d IN LISTS direct)
		string(APPEND text "    import ${d}: \"${OUT}/${d}.cone\"\n")
	endforeach()
	string(APPEND text "}\n")
	file(WRITE ${OUT}/${name}.conebuild "${text}")
endfunction()

function(compile name)
	execute_process(COMMAND ${CONEC} -o ${OUT} ${OUT}/${name}.conebuild
		RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
	if(NOT rc EQUAL 0)
		message(FATAL_ERROR "the bootstrap could not compile ${name}:\n${log}")
	endif()
endfunction()

set(OBJS "")
foreach(row IN LISTS PKGS)
	split("${row}" name imps more)
	set(files ${REPO}/packages/${name}/src/${name}.cone)
	foreach(m IN LISTS more)
		list(APPEND files ${REPO}/packages/${name}/src/${m}.cone)
	endforeach()
	closure(${name} deps)
	describe(${name} library "${files}" "${imps}" "${deps}")
	compile(${name})
	list(APPEND OBJS ${OUT}/${name}${OBJ})
endforeach()

set(files "")
foreach(m IN LISTS CONGO_SRC)
	list(APPEND files ${REPO}/tools/congo/src/${m})
endforeach()
set(all "")
foreach(row IN LISTS PKGS)
	split("${row}" n imps more)
	list(APPEND all ${n})
endforeach()
describe(congo executable "${files}" "${CONGO_IMPORTS}" "${all}")
compile(congo)
list(APPEND OBJS ${OUT}/congo${OBJ})

if(CMAKE_HOST_WIN32)
	execute_process(COMMAND ${LINKER} /NOLOGO ${OBJS} ${CONESTD} /OUT:${EXE}
		/SUBSYSTEM:CONSOLE msvcrt.lib legacy_stdio_definitions.lib /INCREMENTAL:NO /DEBUG
		${WINLIBS}
		RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
else()
	# Drop what nothing reaches: Congo's Windows-only calls (util.cone's kernel32
	# externs) have no definition here, as in congo.py's release link
	if(CMAKE_HOST_APPLE)
		set(STRIP -Wl,-dead_strip)
	else()
		set(STRIP -Wl,--gc-sections)
	endif()
	execute_process(COMMAND ${LINKER} ${OBJS} ${CONESTD} -o ${EXE} ${STRIP} -lm -lpthread -ldl
		RESULT_VARIABLE rc OUTPUT_VARIABLE log ERROR_VARIABLE log)
endif()
if(NOT rc EQUAL 0)
	message(FATAL_ERROR "the bootstrap could not link congo:\n${log}")
endif()
