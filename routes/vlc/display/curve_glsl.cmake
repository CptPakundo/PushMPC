# curve_glsl.cmake: PushMPC's SDR to HDR curve for the OpenGL outputs, made from its one text (engine/shaders/sdr_curve.hlsli) as GLSL 1.20, which a Mac's window has: no whole numbers, no
# initialiser lists, no constants made of values. pm_curve_glsl(<var> <text of the hlsli>): the constants, matrices and functions named below, spelled in GLSL. Whatever is not known
# here stops the build: a function that is gone or new, a word nobody declared, an operator or a number GLSL 1.20 lacks. The result is held against the curve's own figures by
# tests/e2e/vlc_glhdr_test.cpp. Without the dither: the picture leaves as half floats, and what rounds it is the system.
set(PM_CURVE_MATRICES M709to2020 M2020to709)
set(PM_CURVE_FUNCTIONS PqOetf PqEotf CurveShoulder CurveGain CurveLuma CurveLight SdrCurve CurveUnder SdrCurveSums To709)
set(PM_CURVE_WORDS define const return float vec2 vec3 vec4 mat3 pow mix max min dot clamp e)   # of GLSL; e: 1e-6
set(PM_CURVE_HEAD [[
float PmPow(float a, float b) { return pow(a, b); }
vec3 PmPow(vec3 a, float b) { return pow(a, vec3(b)); }
float PmSat(float a) { return clamp(a, 0.0, 1.0); }
vec3 PmSat(vec3 a) { return clamp(a, 0.0, 1.0); }
vec3 PmMul(mat3 rows, vec3 v) { return v * rows; }
]])   # a mat3 is filled by columns, hlsl's by rows: so the vector stands in front

function(pm_curve_glsl var hlsl)
  string(REGEX REPLACE "[ \t]*//[^\n]*" "" src "\n${hlsl}\n")
  if(src MATCHES "[@\\\\]")
    message(FATAL_ERROR "sdr_curve.hlsli: a character curve_glsl.cmake does not know: ${CMAKE_MATCH_0}")
  endif()
  string(REPLACE ";" "@" src "${src}")   # CMake's own mark between the parts of a list
  set(out "")
  string(REGEX MATCHALL "\n#define [^\n]*" defines "${src}")
  foreach(line IN LISTS defines)
    if(NOT line MATCHES "[0-9]u$")   # the dither's whole numbers
      string(APPEND out "${line}")
    endif()
  endforeach()
  foreach(name IN LISTS PM_CURVE_MATRICES)
    if(NOT src MATCHES "\nstatic const float3x3 ${name} = { ([-0-9., ]+) }@\n")
      message(FATAL_ERROR "sdr_curve.hlsli: no matrix ${name} as curve_glsl.cmake knows them")
    endif()
    string(APPEND out "\nconst mat3 ${name} = mat3(${CMAKE_MATCH_1})@")
  endforeach()
  foreach(name IN LISTS PM_CURVE_FUNCTIONS)
    if(NOT src MATCHES "\n(float3? ${name}\\([^\n]*)\n")
      message(FATAL_ERROR "sdr_curve.hlsli: no function ${name}")
    endif()
    set(text "${CMAKE_MATCH_1}")
    if(text MATCHES "{$")   # over several lines, to the brace at a line's begin
      string(FIND "${src}" "\n${text}" at)
      string(SUBSTRING "${src}" ${at} -1 rest)
      string(FIND "${rest}" "\n}" end)
      math(EXPR end "${end} + 1")
      string(SUBSTRING "${rest}" 1 ${end} text)
    endif()
    string(REPLACE "const float" "float" text "${text}")
    string(REGEX REPLACE "([A-Za-z0-9]+\\([^()]*\\))\\.xxx" "float3(\\1)" text "${text}")
    foreach(word "pow PmPow" "saturate PmSat" "mul PmMul" "lerp mix")
      separate_arguments(word)
      list(POP_FRONT word from to)
      string(REGEX REPLACE "([^A-Za-z0-9_])${from}\\(" "\\1${to}(" text "${text}")
    endforeach()
    string(REGEX REPLACE "float([234])([^x0-9A-Za-z_])" "vec\\1\\2" text "${text}")
    string(APPEND out "\n${text}")
  endforeach()
  # what is left has to be GLSL 1.20 of names this text declares
  if(out MATCHES "([%&|^~!]|\\[|\\]|<<|>>|= *{|[0-9]u|[0-9]f|0x)")
    message(FATAL_ERROR "sdr_curve.hlsli: \"${CMAKE_MATCH_1}\" is not known to curve_glsl.cmake")
  endif()
  set(known ${PM_CURVE_WORDS} PmPow PmSat PmMul)
  string(REGEX MATCHALL "(#define|float|vec2|vec3|vec4|mat3) [A-Za-z_][A-Za-z0-9_]*" declared "${out}")
  foreach(d IN LISTS declared)
    string(REGEX REPLACE ".* " "" d "${d}")
    list(APPEND known ${d})
  endforeach()
  string(REGEX REPLACE "\\.[xyzwrgb]+" "" words "${out}")   # parts of a vector
  string(REGEX MATCHALL "[A-Za-z_][A-Za-z0-9_]*" words "${words}")
  list(REMOVE_DUPLICATES words)
  list(REMOVE_ITEM words ${known})
  if(words)
    message(FATAL_ERROR "sdr_curve.hlsli: ${words}: not known to curve_glsl.cmake")
  endif()
  string(REPLACE "@" ";" out "${out}")
  set(${var} "${PM_CURVE_HEAD}${out}\n" PARENT_SCOPE)
endfunction()
