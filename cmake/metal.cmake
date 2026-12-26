find_program(G2C_SPIRV_CROSS spirv-cross REQUIRED)
if(G2C_IOS)
    set(G2C_METAL_SDK iphoneos)
    if(CMAKE_OSX_SYSROOT MATCHES "[Ii][Pp]hone[Ss]imulator")
        set(G2C_METAL_SDK iphonesimulator)
    endif()
    set(G2C_METAL_MIN 16.0)
else()
    set(G2C_METAL_SDK macosx)
    set(G2C_METAL_MIN 13.0)
endif()
if(CMAKE_OSX_DEPLOYMENT_TARGET)
    set(G2C_METAL_MIN "${CMAKE_OSX_DEPLOYMENT_TARGET}")
endif()

set(G2C_METAL_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/gpu_shaders_metal.hpp")
set(G2C_METAL_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tools/build_metal.py")
set(G2C_SPIRV_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/runtime/gx/gpu_shaders_spirv.hpp")
add_custom_command(
    OUTPUT "${G2C_METAL_HEADER}"
    COMMAND "${Python3_EXECUTABLE}" "${G2C_METAL_SCRIPT}"
        --spirv-cross "${G2C_SPIRV_CROSS}" --sdk "${G2C_METAL_SDK}" --deployment-target "${G2C_METAL_MIN}"
        --input "${G2C_SPIRV_HEADER}" --output "${G2C_METAL_HEADER}"
    DEPENDS "${G2C_METAL_SCRIPT}" "${G2C_SPIRV_HEADER}" "${G2C_SPIRV_CROSS}"
    COMMENT "Compiling GX Metal shaders for ${G2C_METAL_SDK}"
    VERBATIM)
target_sources(g2c_runtime PRIVATE "${G2C_METAL_HEADER}")
target_include_directories(g2c_runtime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
