# SPDX-License-Identifier: AGPL-3.0-or-later
# The portable core (../../../core), built as an ESP-IDF component. Nothing is copied: the sources are the ones
# the host tests run.
set(core "${CMAKE_CURRENT_LIST_DIR}/../../../core")
idf_component_register(
  SRCS "${core}/src/sg_encode.c" "${core}/src/sg_enroll.c" "${core}/src/sg_flow.c" "${core}/src/sg_identity.c" "${core}/src/sg_pairing.c" "${core}/src/sg_status.c" "${core}/src/sg_status_parse.c"
       "${core}/src/sg_sha256.c" "${core}/src/sg_view.c" "${core}/src/sg_cards.c" "${core}/src/sg_rotation.c"
       "${core}/src/sg_shape.c" "${core}/src/sg_face.c" "${core}/src/sg_hubviews.c" "${core}/src/sg_release.c" "${core}/src/sg_dark.c"
       "${core}/third_party/monocypher/monocypher.c"
       "${core}/third_party/monocypher/monocypher-ed25519.c"
  INCLUDE_DIRS "${core}/include"
  PRIV_INCLUDE_DIRS "${core}/third_party/monocypher")
