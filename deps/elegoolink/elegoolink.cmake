# Elegoo's elegoo-link SDK (Apache-2.0) with its cloud features, for AISlicer's Elegoo account printing
# (docs/plan/DECISIONS.md #24). Pinned to a commit; ElegooSlicer follows origin/main.
#
# The cloud build links the Agora RTM SDK that elegoo-link carries prebuilt in thirdparty/agora/. It
# has no licence that allows passing it on: it is downloaded here with the SDK, installed into
# ${DESTDIR}/bin, copied next to AISlicer by the app build, and never committed.
#
# At this commit the ENABLE_CLOUD_FEATURES option builds the cloud sources but never defines the
# macro that elegoo_link.cpp and the headers test, so elegoolink-cloud.cmake adds that definition.
orcaslicer_add_cmake_project(elegoolink
    GIT_REPOSITORY      https://github.com/ELEGOO-3D/elegoo-link.git
    GIT_TAG             ec2d2269b588608a1b9ccb4ff9627ddb758ea482
    PATCH_COMMAND       ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_LIST_DIR}/elegoolink-cloud.cmake
    DEPENDS dep_ixwebsocket dep_PahoMqttCpp ${CURL_PKG} ${OPENSSL_PKG}
    CMAKE_ARGS
        -DBUILD_EXAMPLES=OFF
        -DBUILD_TESTS=OFF
        -DBUILD_SHARED_LIBS=OFF
        -DENABLE_CLOUD_FEATURES=ON
)
