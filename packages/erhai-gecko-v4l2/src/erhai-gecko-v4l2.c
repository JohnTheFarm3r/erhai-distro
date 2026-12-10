// SPDX-License-Identifier: GPL-2.0-only
/*
 * erhai-gecko-v4l2: VP9 through the hardware video decoder in Firefox.
 *
 * Firefox decodes VP9 with the FFmpeg build it bundles (libmozavcodec)
 * whenever that build has a VP9 decoder, and the bundled build has no V4L2
 * decoders: VP9 never reaches the system FFmpeg and its vp9_v4l2m2m
 * decoder. Preloaded into the session, this library takes the place of
 * NSPR's PR_FindSymbol and PR_FindFunctionSymbol. When Firefox looks up the
 * decoder search functions of the bundled library, it gets wrappers that
 * leave out the VP9 decoders, so Firefox decodes VP9 with the system
 * FFmpeg. Nothing else is changed, and programs without NSPR never call
 * these functions.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdatomic.h>
#include <string.h>

typedef struct PRLibrary PRLibrary;
typedef void *(*find_symbol_fn)(PRLibrary *lib, const char *name);

/* The first members of AVCodec and AVCodecDescriptor, the same in every
 * libavcodec version. */
struct codec {
	const char *name;
	const char *long_name;
	int type;
	int id;
};
typedef const struct codec *(*iterate_fn)(void **opaque);
typedef const struct codec *(*find_id_fn)(int id);
typedef const struct codec *(*find_name_fn)(const char *name);
typedef const int *(*descriptor_fn)(const char *name);

static _Atomic(iterate_fn) real_iterate;
static _Atomic(find_id_fn) real_find_id;
static _Atomic(find_name_fn) real_find_name;
/* The id of VP9 in the bundled library: the numbering of the codec ids
 * changes between libavcodec versions. */
static atomic_int bundled_vp9 = -1;

static int is_vp9(const struct codec *c)
{
	return c && c->id == atomic_load(&bundled_vp9);
}

static const struct codec *iterate(void **opaque)
{
	iterate_fn real = atomic_load(&real_iterate);
	const struct codec *c;

	if (!real)
		return NULL;
	do
		c = real(opaque);
	while (is_vp9(c));
	return c;
}

static const struct codec *find_id(int id)
{
	find_id_fn real = atomic_load(&real_find_id);
	const struct codec *c = real ? real(id) : NULL;

	return is_vp9(c) ? NULL : c;
}

static const struct codec *find_name(const char *name)
{
	find_name_fn real = atomic_load(&real_find_name);
	const struct codec *c = real ? real(name) : NULL;

	return is_vp9(c) ? NULL : c;
}

/* The VP9 id of the bundled library that sym is in, or -1 when sym is not
 * in the bundled library. */
static int bundled_vp9_id(void *sym)
{
	Dl_info info;
	const char *base;
	descriptor_fn descriptor;
	const int *d;
	void *lib;

	if (!sym || !dladdr(sym, &info) || !info.dli_fname)
		return -1;
	base = strrchr(info.dli_fname, '/');
	if (strcmp(base ? base + 1 : info.dli_fname, "libmozavcodec.so"))
		return -1;
	lib = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD);
	if (!lib)
		return -1;
	descriptor = (descriptor_fn)dlsym(lib, "avcodec_descriptor_get_by_name");
	d = descriptor ? descriptor("vp9") : NULL;
	dlclose(lib);
	return d ? *d : -1;
}

static void *filter(const char *name, void *sym)
{
	void *wrapper;
	int vp9;

	if (!sym)
		return sym;
	if (!strcmp(name, "av_codec_iterate"))
		wrapper = (void *)iterate;
	else if (!strcmp(name, "avcodec_find_decoder"))
		wrapper = (void *)find_id;
	else if (!strcmp(name, "avcodec_find_decoder_by_name"))
		wrapper = (void *)find_name;
	else
		return sym;
	vp9 = bundled_vp9_id(sym);
	if (vp9 < 0)
		return sym;
	atomic_store(&bundled_vp9, vp9);
	if (wrapper == (void *)iterate)
		atomic_store(&real_iterate, (iterate_fn)sym);
	else if (wrapper == (void *)find_id)
		atomic_store(&real_find_id, (find_id_fn)sym);
	else
		atomic_store(&real_find_name, (find_name_fn)sym);
	return wrapper;
}

__attribute__((visibility("default")))
void *PR_FindSymbol(PRLibrary *lib, const char *name)
{
	static _Atomic(find_symbol_fn) real;
	find_symbol_fn f = atomic_load(&real);

	if (!f) {
		f = (find_symbol_fn)dlsym(RTLD_NEXT, "PR_FindSymbol");
		if (!f)
			return NULL;
		atomic_store(&real, f);
	}
	return filter(name, f(lib, name));
}

__attribute__((visibility("default")))
void *PR_FindFunctionSymbol(PRLibrary *lib, const char *name)
{
	static _Atomic(find_symbol_fn) real;
	find_symbol_fn f = atomic_load(&real);

	if (!f) {
		f = (find_symbol_fn)dlsym(RTLD_NEXT, "PR_FindFunctionSymbol");
		if (!f)
			return NULL;
		atomic_store(&real, f);
	}
	return filter(name, f(lib, name));
}
