#include <stdio.h>

int cmm_read(void) {
	int value = 0;
	if(scanf("%d", &value) != 1) {
		return 0;
	}
	return value;
}

int cmm_write(int value) {
	printf("%d\n", value);
	return 0;
}
