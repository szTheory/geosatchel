#ifndef GS_LIBFUTURO_PROFILE_H
#define GS_LIBFUTURO_PROFILE_H

#include <libfuturo/libfuturo.h>

#include <stdbool.h>

typedef struct lf_geosatchel_state lf_geosatchel_state;

#define LF_GEOSATCHEL_PROFILE "geosatchel-ngpc-diagnostic-v1"
#define LF_GEOSATCHEL_PACKAGE_CONFIGURATION "ngpc-package-boot"
#define LF_GEOSATCHEL_ORIGINAL_CONFIGURATION "ngp-authored-diagnostic"

lf_status lf_geosatchel_profile(const char *configuration, lf_profile *out);
lf_status lf_geosatchel_create(lf_allocate_fn allocate, lf_deallocate_fn deallocate,
                              void *context, lf_geosatchel_state **out);
void lf_geosatchel_destroy(lf_geosatchel_state *state);
lf_status lf_geosatchel_input(lf_geosatchel_state *state, const lf_input *input);
lf_status lf_geosatchel_load(lf_geosatchel_state *state, const lf_load_request *request,
                            lf_load_result *out);
bool lf_geosatchel_media_supported(const char *configuration);
lf_status lf_geosatchel_copy_media(lf_geosatchel_state *state, uint8_t *destination,
                                  size_t capacity_bytes, lf_media_info *out);
lf_status lf_geosatchel_import_media(lf_geosatchel_state *state, const char *identity,
                                    const uint8_t *source, size_t extent_bytes);
lf_status lf_geosatchel_run(lf_geosatchel_state *state, const lf_run_request *request,
                           lf_run_result *out);

#endif
