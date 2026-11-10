#include <stdio.h>
#include <stdlib.h>

int main(int argc, char* argv[]) {
	if (argc != 2) {
		fprintf(stderr, "Usage: %s <file>\n", argv[0]);
		return 1;
	}

	FILE* file = fopen(argv[1], "r");
	if (file == NULL) {
		perror("fopen");
		return 1;
	}

	int c;
	while ((c = fgetc(file)) != EOF) {
		putchar(c);
	}

	putchar('\n');

	fclose(file);
	return 0;
}