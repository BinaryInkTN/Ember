#ifndef AROMA_COMMUNITY_CHAT_LOCAL_DB_H
#define AROMA_COMMUNITY_CHAT_LOCAL_DB_H

#include <stdbool.h>
#include <stddef.h>


bool local_db_open(const char *data_dir, char *error, size_t error_size);
void local_db_close(void);
bool local_db_available(void);


char *local_db_load_identity(size_t *out_len);
char *local_db_load_store(size_t *out_len);

bool local_db_save_identity(const char *json, size_t len);
bool local_db_save_store(const char *json, size_t len);

#endif
