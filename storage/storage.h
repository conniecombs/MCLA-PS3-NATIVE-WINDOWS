#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns zero on success. No caller may retry an invalid guest path with the
   SDK's working-directory or extracted-dump fallback. */
int mcla_resolve(const char* guest, char* host, size_t capacity, int writing);
int mcla_saving(void);
#define MCLA_FS_MODIFIES(flags) (((flags) & (3 | CELL_FS_O_CREAT | CELL_FS_O_TRUNC | CELL_FS_O_APPEND)) != 0)

#ifdef __cplusplus
}
#include <filesystem>
#include <string_view>

namespace storage {
void configure_paths();
std::filesystem::path save_root();
bool safe_name(std::string_view name);
bool safe_path(const std::filesystem::path& path, bool writing);
}

void install_storage();
#endif
