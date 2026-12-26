/* cdda2qoa: one CD audio track of a disc image (raw 2352-byte sectors: 44.1 kHz, 16-bit stereo) as a QOA file, the
   music format wipeout-rewrite plays. For the first start on the RG DS Plus (extract-data.py); MIT, as the port.

     cdda2qoa IMAGE.bin FIRST_SECTOR SECTORS OUT.qoa */
#include <stdio.h>
#include <stdlib.h>
#define QOA_IMPLEMENTATION
#include "qoa.h"

int main(int argc, char **argv)
{
	if (argc != 5) { fprintf(stderr, "usage: cdda2qoa IMAGE.bin FIRST_SECTOR SECTORS OUT.qoa\n"); return 2; }
	long first = atol(argv[2]), sectors = atol(argv[3]);
	FILE *f = fopen(argv[1], "rb");
	if (!f || sectors <= 0) { perror(argv[1]); return 1; }
	size_t bytes = (size_t)sectors * 2352;
	short *pcm = malloc(bytes);
	if (!pcm || fseek(f, first * 2352L, SEEK_SET) != 0 || fread(pcm, 1, bytes, f) != bytes) {
		fprintf(stderr, "cdda2qoa: can't read %ld sectors at %ld of %s\n", sectors, first, argv[1]);
		return 1;
	}
	fclose(f);
	qoa_desc q = { .channels = 2, .samplerate = 44100, .samples = (unsigned int)(bytes / 4) };
	if (!qoa_write(argv[4], pcm, &q)) { fprintf(stderr, "cdda2qoa: can't write %s\n", argv[4]); return 1; }
	free(pcm);
	return 0;
}
