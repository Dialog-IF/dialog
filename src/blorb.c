#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "common.h"
#include "arena.h"
#include "ast.h"
#include "blorb.h"
#include "report.h"

enum {
	RES_NONE = 0,
	RES_EXEC,
	RES_PNG,
	RES_JPEG,
	RES_MP3,
	RES_OGG,
	RES_AIFF,
};

struct blorb_resource {
	uint32_t size; // How big this file is
	uint32_t offset; // Where in the blorb it begins
	uint32_t altoffset; // Where in the blorb its alt text begins
	int16_t type; // FILE_*
	int16_t id; // 0 executable, 1 cover, 3+ Dialog resources
	// (For historical reasons, the SOUND_EFFECT opcode can only play
	//  resources with IDs >2, so the Blorb resource ID is the Dialog
	//  resource ID + 3)
	char *path; // NULL to use buf instead
	char *alt;
	uint8_t *buf;
};

static struct blorb_resource *blorb_resource = NULL;
static int n_blorb_resource = 0;

static uint32_t coverw, coverh;
static int covertype;

static char *strbuf; // For building the ifiction record
static int strsize, strpos;

static const char* usage_4cc(int type) {
	switch(type) {
		case RES_EXEC:
			return "Exec";
		case RES_PNG:
		case RES_JPEG:
			return "Pict";
		case RES_MP3:
		case RES_OGG:
		case RES_AIFF:
			return "Snd ";
		default:
			report(LVL_ERR, 0, "Tried to embed a resource with no type");
			exit(1);
	}
}

static const char* type_4cc(int type) {
	switch(type) {
		case RES_EXEC:
			return "ZCOD";
		case RES_PNG:
			return "PNG ";
		case RES_JPEG:
			return "JPEG";
		case RES_MP3:
			return "MP3 ";
		case RES_OGG:
			return "OGGV";
		case RES_AIFF:
			report(LVL_ERR, 0, "AIFF chunks have no 4cc");
			exit(1);
		default:
			report(LVL_ERR, 0, "Tried to get a 4cc for a resource with no type");
			exit(1);
	}
}

static uint32_t blorb_resource_size(struct blorb_resource *res) {
	// The actual size of the chunk, in bytes - INCLUDING the header
	return (
		res->size +
		(res->type == RES_AIFF ? 0 : 8)
		// Chunk header not needed for AIFF
		// (because it's already a FORM)
		+ 1
	) & ~1; // Round to the next two-byte boundary
}

static struct blorb_resource* add_resource() {
	struct blorb_resource *res = NULL;
	
	blorb_resource = realloc(blorb_resource, ++n_blorb_resource * sizeof(*blorb_resource)); // Allocate new space
	if(!blorb_resource) { // Unlikely to ever happen
		report(LVL_ERR, 0, "Failed to allocate: %s", strerror(errno));
		exit(1);
	}
	res = blorb_resource + n_blorb_resource - 1;
	
	res->size = 0;
	res->offset = 0;
	res->altoffset = 0;
	res->type = RES_NONE;
	res->id = -1;
	res->path = NULL;
	res->alt = NULL;
	res->buf = NULL;
	
	return res;
}

// Stat a file to get its size, then look for magic numbers
static void analyze_file(char *path, int *type, uint32_t *size, int is_cover) {
	FILE *f;
	struct stat st;
	uint32_t read;
	uint8_t *buf;

	const uint8_t png_magic[8] = {137, 'P', 'N', 'G', 13, 10, 26, 10};
	const uint8_t jpeg_magic1[4] = {0xff, 0xd8, 0xff, 0xe0}; // JPEG doesn't actually have a magic number, but the vast, _vast_ majority of JPEG files start with these four bytes, then two other bytes, then the next four
	const uint8_t jpeg_magic2[4] = {'J', 'F', 'I', 'F'};
	const uint8_t form_magic[4] = {'F', 'O', 'R', 'M'};
	const uint8_t aiff_magic[4] = {'A', 'I', 'F', 'F'};
	const uint8_t ogg_magic[4] = {'O', 'g', 'g', 'S'}; // Technically this only confirms Ogg, not Ogg Vorbis, but other Ogg data is rare and confirming Vorbis is harder
	const uint8_t mp3_magic[3] = {'I', 'D', '3'}; // MP3 likewise lacks a magic number; we test for ID3 tags and also for common two-byte file starts without ID3 tags

	static const uint32_t max_file_size = 0x1000000UL;

	f = fopen(path, "rb");
	if(!f) {
		report(LVL_ERR, 0, "Failed to open \"%s\": %s", path, strerror(errno));
		exit(1);
	}

	if(fstat(fileno(f), &st)) {
		report(LVL_ERR, 0, "Failed to obtain file size for \"%s\": %s", path, strerror(errno));
		exit(1);
	}
	if(st.st_size > max_file_size) {
		report(LVL_ERR, 0, "Resource file %s is too large: %lu bytes (maximum is %lu)", path, st.st_size, max_file_size);
		exit(1);
	}
	
	*size = (uint32_t) st.st_size;
	buf = malloc(*size);
	read = fread(buf, *size, 1, f);
	fclose(f);
	
	if(read != 1) {
		report(LVL_ERR, 0, "Failed to read data from file %s", path);
		exit(1);
	}
	
	// Now we have our buffer; it's time to figure out the file type
	// Use the most accurate checks first (the ones that check the most bytes)
	if(*size >= 0x18 && !memcmp(buf, png_magic, 8)) {
		*type = RES_PNG;
		if(is_cover) { // Also need its dimensions
			covertype = RES_PNG;
			coverw =
				(buf[0x10] << 24) |
				(buf[0x11] << 16) |
				(buf[0x12] <<  8) |
				(buf[0x13] <<  0);
			coverh =
				(buf[0x14] << 24) |
				(buf[0x15] << 16) |
				(buf[0x16] <<  8) |
				(buf[0x17] <<  0);
		}
	} else if(*size >= 12 && !memcmp(buf, jpeg_magic1, 4) && !memcmp(buf+6, jpeg_magic2, 4)) {
		*type = RES_JPEG;
		if(is_cover) { // Also need its dimensions
			covertype = RES_JPEG;
			uint32_t pos = 4; // Position in the file: right after the first magic numbers
			int block;
			for(;;) {
				block = (buf[pos] << 8) | buf[pos+1]; // 16-bit block length
				pos += block; // Skip this block (the first one will never have the image size in it)
				if(pos+9 >= *size || buf[pos] != 0xff) {
					report(LVL_ERR, 0, "Cover art %s appears to be a JPEG, but cannot be parsed", path);
					exit(1); // File was recognized as JPEG, but is malformed (no start-of-frame block)
				}
				if(buf[pos+1] == 0xc0 || buf[pos+1] == 0xc2) { // "Start of frame" block contains the image size: [ffc0] [16-bit block length] [8-bit precision] [16-bit x] [16-bit y]
					break;
				}
				pos += 2; // Skip this block marker, it's not the one we want
			}
			
			coverh = (buf[pos+5] << 8) | buf[pos+6]; // These are in the opposite order the spec suggests, and I don't understand why
			coverw = (buf[pos+7] << 8) | buf[pos+8];
		}
	} else if(*size >= 12 && !memcmp(buf, form_magic, 4) && !memcmp(buf+8, aiff_magic, 4)) {
		*type = RES_AIFF;
	} else if(*size >= 4 && !memcmp(buf, ogg_magic, 4)) {
		*type = RES_OGG;
	} else if(*size >= 3 && (
		!memcmp(buf, mp3_magic, 3) ||
		(buf[0] == 0xff && (
			buf[1] == 0xfb || buf[1] == 0xf3 || buf[1] == 0xf2
		))
	)) {
		*type = RES_MP3;
	} else {
		*type = RES_NONE; // Not a resource that can go in a blorb, so don't worry about it
	}
}

static void add_resource_from_path(char *path, char *alt, int id) {
	uint32_t size;
	int type;
	
	if(!path) return; // http, https, and mailto resources have no paths
	analyze_file(path, &type, &size, id==1);
	if(type == RES_NONE) return; // Not something that can be put in a blorb
	
	struct blorb_resource *res = add_resource();
	res->path = path;
	res->alt = alt; // Can be NULL
	res->id = id;
	res->size = size;
	res->type = type;
}

static void addstr(char *str) {
	int len = strlen(str);

	if(strpos + len > strsize) {
		strsize = (strpos + len + 8) * 2;
		strbuf = realloc(strbuf, strsize);
	}

	memcpy(strbuf + strpos, str, len);
	strpos += len;
}

static void addstr_escape(char *str, int allow_par) {
	int n = 0, i, pend_space;
	char *buf;

	for(i = 0; str[i]; i++) {
		if(str[i] == '&') {
			n += 5;
		} else if(str[i] == '<' || str[i] == '>') {
			n += 4;
		} else if(str[i] == '\n' && str[i + 1] == '\n') {
			i++;
			n += 5;
		} else {
			n++;
		}
	}

	buf = malloc(n + 1);
	n = 0;
	pend_space = 0;
	for(i = 0; str[i]; i++) {
		if(str[i] == '&') {
			if(pend_space) {
				if(n) buf[n++] = ' ';
				pend_space = 0;
			}
			memcpy(buf + n, "&amp;", 5);
			n += 5;
		} else if(str[i] == '<') {
			if(pend_space) {
				if(n) buf[n++] = ' ';
				pend_space = 0;
			}
			memcpy(buf + n, "&lt;", 4);
			n += 4;
		} else if(str[i] == '>') {
			if(pend_space) {
				if(n) buf[n++] = ' ';
				pend_space = 0;
			}
			memcpy(buf + n, "&gt;", 4);
			n += 4;
		} else if(allow_par && str[i] == '\n' && str[i + 1] == '\n') {
			do {
				i++;
			} while(str[i + 1] == '\n');
			memcpy(buf + n, "<br/>", 5);
			n += 5;
			pend_space = 0;
		} else if(str[i] == ' ' || str[i] == '\n') {
			pend_space = 1;
		} else {
			if(pend_space) {
				if(n) buf[n++] = ' ';
				pend_space = 0;
			}
			buf[n++] = str[i];
		}
	}
	buf[n] = 0;
	addstr(buf);
	free(buf);
}

static void build_ifiction(struct program *prg, char *coveralt, int zver) {
	char buf[64];

	addstr("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
	addstr("<ifindex version=\"1.0\" xmlns=\"http://babel.ifarchive.org/protocol/iFiction/\">\n");
	addstr("  <story>\n");
	addstr("    <identification>\n");
	addstr("      <ifid>");
	addstr(prg->meta_ifid);
	addstr("</ifid>\n");
	addstr("      <format>zcode</format>\n");
	addstr("    </identification>\n");
	addstr("    <bibliographic>\n");
	addstr("      <title>");
	addstr_escape(prg->meta_title, 0);
	addstr("</title>\n");
	addstr("      <author>");
	addstr_escape(prg->meta_author, 0);
	addstr("</author>\n");
	if(prg->meta_noun) {
		addstr("      <headline>");
		addstr_escape(prg->meta_noun, 0);
		addstr("</headline>\n");
	}
	addstr("      <group>Dialog</group>\n");
	if(prg->meta_blurb) {
		addstr("      <description>");
		addstr_escape(prg->meta_blurb, 1);
		addstr("</description>\n");
	}
	addstr("    </bibliographic>\n");
	if(covertype) {
		if(coverw > 1200 || coverh > 1200) {
			report(LVL_ERR, 0, "Maximum dimensions for cover image: 1200 x 1200 pixels.");
			exit(1);
		}
		addstr("    <cover>\n");
		if(covertype == RES_PNG) {
			addstr("      <format>png</format>\n");
		} else {
			addstr("      <format>jpeg</format>\n");
		}
		snprintf(buf, sizeof(buf), "%d", coverh);
		addstr("      <height>");
		addstr(buf);
		addstr("</height>\n");
		snprintf(buf, sizeof(buf), "%d", coverw);
		addstr("      <width>");
		addstr(buf);
		addstr("</width>\n");
		if(coveralt) {
			addstr("      <description>");
			addstr_escape(coveralt, 0);
			addstr("</description>\n");
		}
		addstr("    </cover>\n");
	}
	addstr("    <releases>\n");
	addstr("      <attached>\n");
	addstr("        <release>\n");
	addstr("          <releasedate>");
	addstr(prg->meta_reldate);
	addstr("</releasedate>\n");
	addstr("          <version>");
	snprintf(buf, sizeof(buf), "%d", prg->meta_release);
	addstr(buf);
	addstr("</version>\n");
	addstr("          <compiler>Dialog compiler</compiler>\n");
	addstr("          <compilerversion>" VERSION "</compilerversion>\n");
	addstr("        </release>\n");
	addstr("      </attached>\n");
	addstr("    </releases>\n");
	addstr("    <colophon>\n");
	addstr("      <generator>Dialog compiler</generator>\n");
	addstr("      <generatorversion>" VERSION "</generatorversion>\n");
	addstr("      <originated>");
	addstr(prg->meta_reldate);
	addstr("</originated>\n");
	addstr("    </colophon>\n");
	if(zver) {
		addstr("    <zcode>\n");
		addstr("      <version>");
		snprintf(buf, sizeof(buf), "%d", zver);
		addstr(buf);
		addstr("</version>\n");
		addstr("      <serial>");
		addstr(prg->meta_serial);
		addstr("</serial>\n");
		addstr("      <release>");
		snprintf(buf, sizeof(buf), "%d", prg->meta_release);
		addstr(buf);
		addstr("</release>\n");
		addstr("      <compiler>Dialog compiler version " VERSION "</compiler>\n");
		if(covertype) {
			addstr("      <coverpicture>1</coverpicture>\n");
		}
		addstr("    </zcode>\n");
	}
	addstr("  </story>\n");
	addstr("</ifindex>\n");
}

static void put32(uint32_t x, FILE *f) {
	fputc((x >> 24) & 0xff, f);
	fputc((x >> 16) & 0xff, f);
	fputc((x >> 8) & 0xff, f);
	fputc((x >> 0) & 0xff, f);
}
static void put4cc(const char code[4], FILE *f) {
	fwrite(code, 4, 1, f);
}
static void putpad(uint32_t size, FILE *f) { // Add a padding zero byte if needed
	if(size & 1) fputc(0, f);
}

static void put_blorb_resource(struct blorb_resource *res, FILE *f) {
	uint8_t *buf = NULL;
	FILE *resfile = NULL;
	uint32_t read;
	
	if(res->buf) { // This resource exists in memory already
		buf = res->buf;
	} else {
		buf = malloc(res->size);
		resfile = fopen(res->path, "rb");
		if(!resfile) {
			report(LVL_ERR, 0, "File %s was opened successfully once, but failed the second time. Something is very wrong.", res->path);
			exit(1);
		}
		read = fread(buf, res->size, 1, resfile);
		if(read != 1) {
			report(LVL_ERR, 0, "File %s was read successfully once, but failed the second time. Something is very wrong.", res->path);
			exit(1);
		}
		fclose(resfile);
	}
	
	report(LVL_WARN, 0, "Resource %d size: %ld", res->id, res->size);
	
	if(res->type == RES_AIFF) { // It's already an IFF, it needs no processing
		fwrite(buf, res->size, 1, f);
	} else { // Everything else needs a 4cc and a size field
		put4cc(type_4cc(res->type), f);
		put32(res->size, f);
		fwrite(buf, res->size, 1, f);
		putpad(res->size, f);
	}
}

// This function handles the logistics of opening and loading the file itself from disk
uint8_t *loadfile(char *fname, uint32_t *fsize) {
	FILE *f;
	struct stat st;
	uint32_t size, read;
	uint8_t *buf;
	
	f = fopen(fname, "rb");
	if(!f) {
		report(LVL_ERR, 0, "Failed to open \"%s\": %s", fname, strerror(errno));
		exit(1);
	}

	if(fstat(fileno(f), &st)) {
		report(LVL_ERR, 0, "Failed to obtain file size for \"%s\": %s", fname, strerror(errno));
		exit(1);
	}
	if(st.st_size > 0x1000000UL) {
		report(LVL_ERR, 0, "Image file %s is too large: %lu bytes (maximum is %lu)", fname, st.st_size, 0x1000000UL);
		exit(1);
	}
	
	size = (uint32_t) st.st_size;
	buf = malloc(size);
	read = fread(buf, size, 1, f);
	fclose(f);
	
	if(read != 1) {
		report(LVL_ERR, 0, "Failed to read data from image file %s", fname);
		exit(1);
	}
	
	if(size < 10) {
		report(LVL_ERR, 0, "Image file %s is too small and likely corrupt: %d bytes", fname, size);
		exit(1);
	}
	
	*fsize = size;
	return buf;
}
// The following functions then handle different formats it could be in
int is_png(uint8_t *buf, uint32_t p_size, int *p_width, int *p_height) { // On success, loads values into p_width and p_height, and returns 0; on failure, returns 1
	uint8_t magic[8] = {137, 'P', 'N', 'G', 13, 10, 26, 10};
	
	if(memcmp(buf, magic, 8) || p_size < 0x18) { // Not a valid PNG file
		return 1;
	}
	
	*p_width =
		(buf[0x10] << 24) |
		(buf[0x11] << 16) |
		(buf[0x12] << 8) |
		(buf[0x13] << 0);
	*p_height =
		(buf[0x14] << 24) |
		(buf[0x15] << 16) |
		(buf[0x16] << 8) |
		(buf[0x17] << 0);
	
	return 0;
}
int is_jpeg(uint8_t *buf, uint32_t p_size, int *p_width, int *p_height) { // Same interface as above - see https://web.archive.org/web/20131016210645/http://www.64lines.com/jpeg-width-height for explanations
	uint8_t magic1[4] = {0xff, 0xd8, 0xff, 0xe0}; // JPEG doesn't actually have a magic number, but the vast, _vast_ majority of JPEG files start with these four bytes, then two other bytes, then the next four
	uint8_t magic2[4] = {'J', 'F', 'I', 'F'};
	
	if(p_size < 12 || memcmp(buf, magic1, 4) || memcmp(buf+6, magic2, 4)) { // Not a JPEG file
		return 1;
	}
	
	uint32_t pos = 4; // Position in the file: right after the first magic numbers
	int block;
	for(;;) {
		block = (buf[pos] << 8) | buf[pos+1]; // 16-bit block length
		pos += block; // Skip this block (the first one will never have the image size in it)
		if(pos+9 >= p_size || buf[pos] != 0xff) {
			return 2; // File was recognized as JPEG, but is malformed (no start-of-frame block)
		}
		if(buf[pos+1] == 0xc0 || buf[pos+1] == 0xc2) { // "Start of frame" block contains the image size: [ffc0] [16-bit block length] [8-bit precision] [16-bit x] [16-bit y]
			break;
		}
		pos += 2; // Skip this block marker, it's not the one we want
	}
	
	*p_height = (buf[pos+5] << 8) | buf[pos+6]; // These are in the opposite order the spec suggests, and I don't understand why
	*p_width = (buf[pos+7] << 8) | buf[pos+8];
	return 0;
}

void emit_blorb(
	char *fname,
	uint8_t *zimage,
	uint32_t zlength,
	struct program *prg,
	int zver,
	char *coverfname,
	char *coveralt)
{
	FILE *f;
	int nres;
	uint32_t imgsize;
	int imgwidth = 0, imgheight = 0;
	uint8_t *imgdata = 0;
	int imgformat = RES_NONE;
	int status;
	struct blorb_resource *exec;

	exec = add_resource(); // 0: Executable
	exec->size = zlength;
	exec->buf = zimage;
	exec->id = 0;
	exec->type = RES_EXEC;

	if(coverfname) {
		add_resource_from_path(coverfname, coveralt, 1); // 1: Cover
	} else if(coveralt) {
		report(LVL_WARN, 0, "Ignoring cover alt text since no cover image was given.");
	}

	if(coverfname) {
		imgdata = loadfile(coverfname, &imgsize);
		if(!(status = is_png(imgdata, imgsize, &imgwidth, &imgheight))) {
			imgformat = RES_PNG;
		} else if(!(status = is_jpeg(imgdata, imgsize, &imgwidth, &imgheight))) {
			imgformat = RES_JPEG;
		} else if(status == 2) { // Malformed file code
			report(LVL_ERR, 0, "Cover image %s appears to be in JPEG format, but contents are malformed", coverfname);
			exit(1);
		} else {
			report(LVL_ERR, 0, "Cover image %s is not in PNG or JPEG format", coverfname);
			exit(1);
		}
	} else if(coveralt) {
		report(LVL_WARN, 0, "Ignoring alt-text since no cover image filename was given.");
	}

	build_ifiction(prg, coveralt, zver);

	f = fopen(fname, "wb");
	if(!f) {
		report(LVL_ERR, 0, "Error opening \"%s\" for output: %s", fname, strerror(errno));
		exit(1);
	}

	// Blorb format (each four chars = four bytes)
	// FORM size IFRS
		// RIdx size nres
			// usge indx offs
			// ...
		// type size datadatadata....
		// ...
		// Fspc 0004 0001
		// IFmd size datadatadata....
		// RDes size nres
			// usge indx alen altaltaltalt....
			// ...
	// (note: chunk/form size never includes 8-byte header)
	
	uint32_t counter = 0;
	counter += 12; // FORM size IFRS
	counter += 12; // RIdx size nres
	for(int i=0; i<n_blorb_resource; i++) {
		counter += 12; // usge indx offs
	}
	for(int i=0; i<n_blorb_resource; i++) {
		blorb_resource[i].offset = counter;
		report(LVL_WARN, 0, "Resource %d is at %ld",
				blorb_resource[i].id, counter);
		counter += blorb_resource_size(blorb_resource+i);
		// type size datadatadata....
	}
	uint32_t fspc = counter;
	if(coverfname) {
		counter += 12; // Fspc 0004 0001
	}
	uint32_t ifmd = counter;
	counter += 8; // IFmd size
	counter += (strpos + 1) & ~1; // datadatadata....
	int has_alt = 0; // How many of the resources have alt text?
	uint32_t alt_size = counter;
	for(int i=0; i<n_blorb_resource; i++) {
		if(!blorb_resource[i].alt) continue;
		if(has_alt++ == 0) counter += 12; // RDes size nres
		blorb_resource[i].altoffset = counter;
		counter += 12; // usge indx alen
		counter += strlen(blorb_resource[i].alt); // altaltaltalt....
	}
	alt_size = counter - alt_size;
	counter = (counter + 1) & ~1; // End on a word boundary
	uint32_t total_size = counter;
	
	put4cc("FORM", f);
	put32(total_size - 8, f);
	report(LVL_WARN, 0, "Total size: %ld", total_size-8);
	put4cc("IFRS", f);
	
	put4cc("RIdx", f);
	put32(12 * n_blorb_resource + 4, f); // 12 per record +4 for nres
	report(LVL_WARN, 0, "RIdx size: %ld", 12 * n_blorb_resource + 4);
	put32(n_blorb_resource, f);
	
	for(int i=0; i<n_blorb_resource; i++) { // usge indx offs
		put4cc(usage_4cc(blorb_resource[i].type), f);
		put32(blorb_resource[i].id, f);
		put32(blorb_resource[i].offset, f);
	}
	
	for(int i=0; i<n_blorb_resource; i++) {
		uint32_t actual = ftell(f);
		report(LVL_WARN, 0, "Resource %d: should be at %ld, actually at %ld",
			blorb_resource[i].id, blorb_resource[i].offset, actual);
		put_blorb_resource(blorb_resource+i, f);
	}
	
	uint32_t actual = ftell(f);
	report(LVL_WARN, 0, "Frontispiece: should be at %ld, actually at %ld",
		fspc, actual);
	if(coverfname) {
		put4cc("Fspc", f);
		put32(4, f);
		put32(1, f);
	}
	
	actual = ftell(f);
	report(LVL_WARN, 0, "Metadata: should be at %ld, actually at %ld",
		ifmd, actual);
	put4cc("IFmd", f);
	put32(strpos, f);
	fwrite(strbuf, strpos, 1, f);
	putpad(strpos, f);
	
	if(has_alt) {
		put4cc("RDes", f);
		put32(alt_size - 8, f);
		put32(has_alt, f);
		
		for(int i=0; i<n_blorb_resource; i++) {
			if(!blorb_resource[i].alt) continue;
			uint32_t actual = ftell(f);
			report(LVL_WARN, 0, "Resource %d alt text: should be at %ld, actually at %ld",
				blorb_resource[i].id, blorb_resource[i].altoffset, actual);
			put4cc(usage_4cc(blorb_resource[i].type), f);
			put32(blorb_resource[i].id, f);
			uint32_t altlen = strlen(blorb_resource[i].alt);
			put32(altlen, f);
			fwrite(blorb_resource[i].alt, altlen, 1, f);
		}
	}
	putpad(alt_size, f);
	
	actual = ftell(f);
	report(LVL_WARN, 0, "End of file: should be at %ld, actually at %ld",
		total_size, actual);

/*	nres = 1 + !!imgdata;

	fwrite("FORM", 4, 1, f);
	put32(
		4 +
		8 + 4 + 12 * nres +
		8 + ((zlength + 1) & ~1) +
		(imgdata?
			8 + 4 +
			8 + ((imgsize + 1) & ~1) : 0) +
		8 + ((strpos + 1) & ~1), f);
	fwrite("IFRS", 4, 1, f);

	fwrite("RIdx", 4, 1, f);
	put32(4 + 12 * nres, f);
	put32(nres, f);
	fwrite("Exec", 4, 1, f);
	put32(0, f);
	put32(12 + 8 + 4 + 12 * nres, f);
	if(imgdata) {
		fwrite("Pict", 4, 1, f);
		put32(1, f);
		put32(12 + 8 + 4 + 12 * nres + 8 + ((zlength + 1) & ~1) + 8 + 4, f);
	}

	fwrite("ZCOD", 4, 1, f);
	put32(((zlength + 1) & ~1), f);
	fwrite(zimage, zlength, 1, f);
	if(zlength & 1) fputc(0, f);

	if(imgdata) {
		fwrite("Fspc", 4, 1, f);
		put32(4, f);
		put32(1, f);

		fwrite((imgformat == RES_PNG ? "PNG " : "JPEG"), 4, 1, f);
		put32(imgsize, f);
		fwrite(imgdata, imgsize, 1, f);
		if(imgsize & 1) fputc(0, f);
	}

	fwrite("IFmd", 4, 1, f);
	put32(strpos, f);
	fwrite(strbuf, strpos, 1, f);
	if(strpos & 1) fputc(0, f);	*/

	fclose(f);
}
