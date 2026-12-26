/*
 * Copyright 2021 Supabase
 * Licensed under the Apache License, Version 2.0 (see ../LICENSE).
 *
 * Modified for openGauss to validate and load the root key at startup
 * and share it read-only across worker threads.
 */

#include <postgres.h>

#include <sodium.h>
#include <utils/builtins.h>
#include <utils/guc.h>
#include <miscadmin.h>
#include <unistd.h>
#include <storage/ipc.h>

#include "pgsodium.h"

PG_MODULE_MAGIC;

#ifdef VAULT_OPENGAUSS
#define process_shared_preload_libraries_in_progress u_sess->misc_cxt.process_shared_preload_libraries_in_progress
extern "C" void _PG_init(void);
#else
void _PG_init(void);
#endif

/* Called only while the postmaster is loading the root key at startup. */
static void
vault_key_error(const char *message)
{
#ifdef VAULT_OPENGAUSS
	/* proc_exit touches syscache locks before they exist at this startup phase. */
	fprintf(stderr, "FATAL: supabase_vault: %s\n", message);
	fflush(stderr);
	_exit(1);
#else
	ereport(FATAL, (errmsg("%s", message)));
#endif
}

void
_PG_init (void)
{
	FILE       *fp;
	char       *secret_buf = NULL;
	size_t      secret_len = 0;
	char       *path;
	char        sharepath[MAXPGPATH];

	if (sodium_init () == -1)
	{
		elog (ERROR,
			"_PG_init: sodium_init() failed cannot initialize supabase_vault");
		return;
	}

	// we're done if not preloaded, otherwise try to get internal shared key
	if (!process_shared_preload_libraries_in_progress)
		return;

	path = (char *) palloc0 (MAXPGPATH);
	get_share_path (my_exec_path, sharepath);
	snprintf (path, MAXPGPATH, "%s/extension/%s", sharepath, PG_GETKEY_EXEC);

	DefineCustomStringVariable ("vault.getkey_script",
		"path to script that returns vault root key",
		NULL, &getkey_script, path, PGC_POSTMASTER, 0, NULL, NULL, NULL);

	if (access (getkey_script, X_OK) == -1)
		vault_key_error("cannot access vault.getkey_script; check path and execute permission");

	if ((fp = popen (getkey_script, "r")) == NULL)
		vault_key_error("could not launch vault.getkey_script");

	/* Validate the command result before touching a process-wide root key. */
	ssize_t key_read = getline (&secret_buf, &secret_len, fp);
	int command_status = pclose (fp);
	if (key_read > 0 && secret_buf[key_read - 1] == '\n')
		secret_buf[--key_read] = '\0';
	unsigned char root_key[crypto_kdf_KEYBYTES];
	size_t decoded_len = 0;
	bool valid = command_status == 0 && key_read == 64 &&
		sodium_hex2bin(root_key, sizeof root_key, secret_buf, (size_t) key_read,
			NULL, &decoded_len, NULL) == 0 && decoded_len == sizeof root_key;
	if (secret_buf != NULL)
	{
		sodium_memzero (secret_buf, secret_len);
		free (secret_buf);
	}
	if (!valid)
	{
		sodium_memzero(root_key, sizeof root_key);
		vault_key_error("getkey command must succeed and return exactly 64 hexadecimal characters");
	}
	bytea *loaded_key = (bytea *) sodium_malloc(crypto_kdf_KEYBYTES + VARHDRSZ);
	if (loaded_key == NULL)
	{
		sodium_memzero(root_key, sizeof root_key);
		vault_key_error("could not allocate protected key memory");
	}
	SET_VARSIZE(loaded_key, crypto_kdf_KEYBYTES + VARHDRSZ);
	memcpy(VARDATA(loaded_key), root_key, sizeof root_key);
	sodium_memzero(root_key, sizeof root_key);
	if (sodium_mprotect_readonly(loaded_key) != 0)
	{
		sodium_free(loaded_key);
		vault_key_error("could not protect root key memory");
	}
	/* Immutable process-wide sodium allocation is shared by openGauss threads. */
	pgsodium_secret_key = loaded_key;
	elog (LOG, "vault primary server secret key loaded");
}
