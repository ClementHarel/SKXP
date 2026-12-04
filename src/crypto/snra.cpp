/*
** snra.cpp — SNRA encrypted game archive, PhysicsFS archiver.
**
** This file is part of mkxp-z (Sénarium fork) and is distributed under the
** GNU General Public License, version 2 or later. See COPYING.
**
** Layout (all integers little-endian):
**
**   0   "SNRA"                         magic
**   4   u8   version (1)
**   5   u8[4] salt                     nonce prefix, random per archive
**   9   u64  directory offset
**   17  u64  directory size (encrypted bytes)
**   25  entry payloads, back to back
**   ... directory
**
** Every payload is ChaCha20 (RFC 8439) with a 32-byte build-time key and a
** 96-bit nonce = salt(4) || entry index (u64). Index 0 is the directory,
** entries are numbered from 1 in directory order. The block counter starts
** at 0 for each payload, so any offset can be decrypted independently.
**
** Directory, once decrypted:
**   "DIR1" | u32 count | count x { u16 nameLen | name (UTF-8, '/') | u64 offset | u64 size }
*/

#include "snra.h"
#include "snra_key.h"
#include "boost-hash.h"

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

/* ---------- ChaCha20 (RFC 8439) ---------- */

static inline uint32_t rotl32(uint32_t v, int c) { return (v << c) | (v >> (32 - c)); }

#define QR(a, b, c, d) \
	a += b; d ^= a; d = rotl32(d, 16); \
	c += d; b ^= c; b = rotl32(b, 12); \
	a += b; d ^= a; d = rotl32(d, 8);  \
	c += d; b ^= c; b = rotl32(b, 7);

static inline uint32_t load32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t load64(const uint8_t *p)
{
	return (uint64_t)load32(p) | ((uint64_t)load32(p + 4) << 32);
}

static inline void store32(uint8_t *p, uint32_t v)
{
	p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}

/* 64-byte keystream block for (key, nonce, counter). */
static void chachaBlock(const uint32_t key[8], const uint8_t nonce[12], uint32_t counter, uint8_t out[64])
{
	uint32_t s[16] = {
		0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
		key[0], key[1], key[2], key[3], key[4], key[5], key[6], key[7],
		counter, load32(nonce), load32(nonce + 4), load32(nonce + 8)
	};
	uint32_t x[16];
	memcpy(x, s, sizeof(x));

	for (int i = 0; i < 10; ++i)
	{
		QR(x[0], x[4], x[8],  x[12]) QR(x[1], x[5], x[9],  x[13])
		QR(x[2], x[6], x[10], x[14]) QR(x[3], x[7], x[11], x[15])
		QR(x[0], x[5], x[10], x[15]) QR(x[1], x[6], x[11], x[12])
		QR(x[2], x[7], x[8],  x[13]) QR(x[3], x[4], x[9],  x[14])
	}

	for (int i = 0; i < 16; ++i)
		store32(out + 4 * i, x[i] + s[i]);
}

static void snraKey(uint32_t key[8])
{
	/* Read both halves through volatile pointers: otherwise the compiler
	 * folds OBF ^ MASK at build time and stores the raw key in the binary. */
	const volatile uint8_t *obf  = SNRA_KEY_OBF;
	const volatile uint8_t *mask = SNRA_KEY_MASK;
	volatile uint8_t raw[32];
	for (int i = 0; i < 32; ++i)
		raw[i] = obf[i] ^ mask[i];
	for (int i = 0; i < 8; ++i)
		key[i] = (uint32_t)raw[4*i] | ((uint32_t)raw[4*i+1] << 8) |
		         ((uint32_t)raw[4*i+2] << 16) | ((uint32_t)raw[4*i+3] << 24);
	for (int i = 0; i < 32; ++i)
		raw[i] = 0;
}

static void snraNonce(const uint8_t salt[4], uint64_t index, uint8_t nonce[12])
{
	memcpy(nonce, salt, 4);
	for (int i = 0; i < 8; ++i)
		nonce[4 + i] = (index >> (8 * i)) & 0xFF;
}

/* Decrypt buf[0..len) that sits at byte offset `pos` of the payload.
 * Works one 64-byte keystream block at a time (whole blocks are XORed as
 * 64-bit words, which the compiler vectorizes). */
static void snraCrypt(const uint32_t key[8], const uint8_t nonce[12], uint64_t pos, uint8_t *buf, uint64_t len)
{
	uint8_t ks[64];

	while (len > 0)
	{
		uint64_t blk  = pos / 64;
		uint32_t skip = (uint32_t)(pos % 64);
		uint32_t n    = (uint32_t)std::min<uint64_t>(64 - skip, len);

		chachaBlock(key, nonce, (uint32_t)blk, ks);

		if (skip == 0 && n == 64)
		{
			uint64_t w[8], k[8];
			memcpy(w, buf, 64);
			memcpy(k, ks, 64);
			for (int i = 0; i < 8; ++i)
				w[i] ^= k[i];
			memcpy(buf, w, 64);
		}
		else
		{
			for (uint32_t i = 0; i < n; ++i)
				buf[i] ^= ks[skip + i];
		}

		buf += n;
		pos += n;
		len -= n;
	}
}

/* ---------- archive structures ---------- */

#define SNRA_MAGIC "SNRA"
#define SNRA_VERSION 1
#define SNRA_HEADER_SIZE 25

struct SNRA_entryData
{
	int64_t offset;
	uint64_t size;
	uint8_t nonce[12];
};

struct SNRA_archiveData
{
	PHYSFS_Io *archiveIo;
	uint32_t key[8];
	BoostHash<std::string, SNRA_entryData> entryHash;
	BoostHash<std::string, BoostSet<std::string> > dirHash;
};

struct SNRA_entryHandle
{
	const SNRA_entryData data;
	const SNRA_archiveData *arch;
	uint64_t currentOffset;
	PHYSFS_Io *io;

	SNRA_entryHandle(const SNRA_entryData &d, const SNRA_archiveData *a)
	    : data(d), arch(a), currentOffset(0)
	{
		io = arch->archiveIo->duplicate(arch->archiveIo);
	}

	SNRA_entryHandle(const SNRA_entryHandle &o)
	    : data(o.data), arch(o.arch), currentOffset(o.currentOffset)
	{
		io = o.io->duplicate(o.io);
	}

	~SNRA_entryHandle() { io->destroy(io); }
};

#define PHYSFS_ALLOC(type) \
	static_cast<type*>(PHYSFS_getAllocator()->Malloc(sizeof(type)))

/* ---------- PHYSFS_Io for one entry ---------- */

static PHYSFS_sint64
SNRA_ioRead(PHYSFS_Io *self, void *buffer, PHYSFS_uint64 len)
{
	SNRA_entryHandle *e = static_cast<SNRA_entryHandle*>(self->opaque);

	if (e->currentOffset >= e->data.size)
		return 0;

	uint64_t toRead = std::min<uint64_t>(e->data.size - e->currentOffset, len);

	if (!e->io->seek(e->io, e->data.offset + e->currentOffset))
		return -1;

	PHYSFS_sint64 got = e->io->read(e->io, buffer, toRead);
	if (got <= 0)
		return got;

	snraCrypt(e->arch->key, e->data.nonce, e->currentOffset, static_cast<uint8_t*>(buffer), (uint64_t)got);
	e->currentOffset += (uint64_t)got;

	return got;
}

static int
SNRA_ioSeek(PHYSFS_Io *self, PHYSFS_uint64 offset)
{
	SNRA_entryHandle *e = static_cast<SNRA_entryHandle*>(self->opaque);

	if (offset > e->data.size)
	{
		PHYSFS_setErrorCode(PHYSFS_ERR_PAST_EOF);
		return 0;
	}

	e->currentOffset = offset;
	return 1;
}

static PHYSFS_sint64
SNRA_ioTell(PHYSFS_Io *self)
{
	return static_cast<SNRA_entryHandle*>(self->opaque)->currentOffset;
}

static PHYSFS_sint64
SNRA_ioLength(PHYSFS_Io *self)
{
	return static_cast<SNRA_entryHandle*>(self->opaque)->data.size;
}

static PHYSFS_Io*
SNRA_ioDuplicate(PHYSFS_Io *self)
{
	const SNRA_entryHandle *e = static_cast<SNRA_entryHandle*>(self->opaque);

	PHYSFS_Io *dup = PHYSFS_ALLOC(PHYSFS_Io);
	*dup = *self;
	dup->opaque = new SNRA_entryHandle(*e);

	return dup;
}

static void
SNRA_ioDestroy(PHYSFS_Io *self)
{
	delete static_cast<SNRA_entryHandle*>(self->opaque);
	PHYSFS_getAllocator()->Free(self);
}

static const PHYSFS_Io SNRA_IoTemplate =
{
	0, /* version */
	0, /* opaque */
	SNRA_ioRead,
	0, /* write */
	SNRA_ioSeek,
	SNRA_ioTell,
	SNRA_ioLength,
	SNRA_ioDuplicate,
	0, /* flush */
	SNRA_ioDestroy
};

/* ---------- directory ---------- */

static void
processDirectories(SNRA_archiveData *data, BoostSet<std::string> &topLevel,
                   char *nameBuf, uint32_t nameLen)
{
	for (uint32_t i = 0; i < nameLen; ++i)
	{
		bool slash = nameBuf[i] == '/';
		if (!slash && i+1 < nameLen)
			continue;

		if (slash)
			nameBuf[i] = '\0';

		topLevel.insert(nameBuf);

		if (slash)
			nameBuf[i] = '/';

		break;
	}

	for (uint32_t i = nameLen; i > 0; i--)
		if (nameBuf[i] == '/')
		{
			nameBuf[i] = '\0';

			const char *dir = nameBuf;
			const char *entry = &nameBuf[i+1];

			BoostSet<std::string> &entryList = data->dirHash[dir];
			entryList.insert(entry);
		}
}

static void*
SNRA_openArchive(PHYSFS_Io *io, const char *, int forWrite, int *claimed)
{
	if (forWrite)
		return NULL;

	uint8_t header[SNRA_HEADER_SIZE];
	if (io->read(io, header, sizeof(header)) != (PHYSFS_sint64)sizeof(header))
		return NULL;

	if (memcmp(header, SNRA_MAGIC, 4) != 0 || header[4] != SNRA_VERSION)
		return NULL;

	*claimed = 1;

	uint64_t dirOffset = load64(header + 9);
	uint64_t dirSize   = load64(header + 17);

	if (dirSize < 8 || dirSize > (64u << 20))
	{
		PHYSFS_setErrorCode(PHYSFS_ERR_CORRUPT);
		return NULL;
	}

	SNRA_archiveData *data = new SNRA_archiveData;
	data->archiveIo = io;
	snraKey(data->key);

	uint8_t salt[4];
	memcpy(salt, header + 5, 4);

	std::vector<uint8_t> dir(dirSize);
	if (!io->seek(io, dirOffset) || io->read(io, dir.data(), dirSize) != (PHYSFS_sint64)dirSize)
	{
		delete data;
		PHYSFS_setErrorCode(PHYSFS_ERR_CORRUPT);
		return NULL;
	}

	uint8_t dirNonce[12];
	snraNonce(salt, 0, dirNonce);
	snraCrypt(data->key, dirNonce, 0, dir.data(), dirSize);

	if (memcmp(dir.data(), "DIR1", 4) != 0)
	{
		/* Wrong key or corrupt archive */
		delete data;
		PHYSFS_setErrorCode(PHYSFS_ERR_CORRUPT);
		return NULL;
	}

	uint32_t count = load32(dir.data() + 4);
	uint64_t p = 8;

	BoostSet<std::string> &topLevel = data->dirHash[""];

	static char nameBuf[1024];

	for (uint32_t n = 0; n < count; ++n)
	{
		if (p + 2 > dirSize) goto corrupt;
		uint32_t nameLen = dir[p] | (dir[p+1] << 8);
		p += 2;

		if (nameLen == 0 || nameLen >= sizeof(nameBuf) || p + nameLen + 16 > dirSize) goto corrupt;

		for (uint32_t i = 0; i < nameLen; ++i)
		{
			char c = (char)dir[p + i];
			nameBuf[i] = (c == '\\') ? '/' : c;
		}
		nameBuf[nameLen] = '\0';
		p += nameLen;

		SNRA_entryData entry;
		entry.offset = (int64_t)load64(dir.data() + p); p += 8;
		entry.size   = load64(dir.data() + p);          p += 8;
		snraNonce(salt, (uint64_t)n + 1, entry.nonce);

		data->entryHash.insert(nameBuf, entry);
		processDirectories(data, topLevel, nameBuf, nameLen);
	}

	return data;

corrupt:
	delete data;
	PHYSFS_setErrorCode(PHYSFS_ERR_CORRUPT);
	return NULL;
}

static PHYSFS_EnumerateCallbackResult
SNRA_enumerateFiles(void *opaque, const char *dirname,
                    PHYSFS_EnumerateCallback cb,
                    const char *origdir, void *callbackdata)
{
	SNRA_archiveData *data = static_cast<SNRA_archiveData*>(opaque);

	std::string _dirname(dirname);

	if (!data->dirHash.contains(_dirname))
		return PHYSFS_ENUM_STOP;

	const BoostSet<std::string> &entries = data->dirHash[_dirname];

	BoostSet<std::string>::const_iterator iter;
	for (iter = entries.cbegin(); iter != entries.cend(); ++iter)
		cb(callbackdata, origdir, iter->c_str());

	return PHYSFS_ENUM_OK;
}

static PHYSFS_Io*
SNRA_openRead(void *opaque, const char *filename)
{
	SNRA_archiveData *data = static_cast<SNRA_archiveData*>(opaque);

	if (!data->entryHash.contains(filename))
		return 0;

	SNRA_entryHandle *entry = new SNRA_entryHandle(data->entryHash[filename], data);

	PHYSFS_Io *io = PHYSFS_ALLOC(PHYSFS_Io);
	*io = SNRA_IoTemplate;
	io->opaque = entry;

	return io;
}

static int
SNRA_stat(void *opaque, const char *filename, PHYSFS_Stat *stat)
{
	SNRA_archiveData *data = static_cast<SNRA_archiveData*>(opaque);

	bool hasFile = data->entryHash.contains(filename);
	bool hasDir  = data->dirHash.contains(filename);

	if (!hasFile && !hasDir)
	{
		PHYSFS_setErrorCode(PHYSFS_ERR_NOT_FOUND);
		return 0;
	}

	stat->modtime    =
	stat->createtime =
	stat->accesstime = 0;
	stat->readonly   = 1;

	if (hasFile)
	{
		stat->filesize = data->entryHash[filename].size;
		stat->filetype = PHYSFS_FILETYPE_REGULAR;
	}
	else
	{
		stat->filesize = 0;
		stat->filetype = PHYSFS_FILETYPE_DIRECTORY;
	}

	return 1;
}

static void
SNRA_closeArchive(void *opaque)
{
	delete static_cast<SNRA_archiveData*>(opaque);
}

static PHYSFS_Io*
SNRA_noop1(void*, const char*) { return 0; }

static int
SNRA_noop2(void*, const char*) { return 0; }

const PHYSFS_Archiver SNRA_Archiver =
{
	0,
	{
		"SNRA",
		"SNRA encrypted game archive",
		"", /* Author */
		"", /* Website */
		0 /* symlinks not supported */
	},
	SNRA_openArchive,
	SNRA_enumerateFiles,
	SNRA_openRead,
	SNRA_noop1, /* openWrite */
	SNRA_noop1, /* openAppend */
	SNRA_noop2, /* remove */
	SNRA_noop2, /* mkdir */
	SNRA_stat,
	SNRA_closeArchive
};
