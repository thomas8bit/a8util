

#include <stdio.h>
#include <stdint.h>


uint16_t table[256];

void make_table(void) {
    uint16_t  x;
    uint16_t sq;

    
    for (x = 0; x < 256; x++) {
        table[x] = x * x;
    }
}


void dump_table(void) {
    uint16_t  x;
    
    for (x = 0; x < 256; x++) {
        if ((x % 8) ==0) {
            printf("\n");
        }
        printf("$%2.2x, ", table[x] & 0xff);
    }
    printf("\n");

    for (x = 0; x < 256; x++) {
        if ((x % 8) ==0) {
            printf("\n");
        }
        printf("$%2.2x, ", table[x] / 256 );
    }
    printf("\n");

}



int main(void) {
    printf("SQR table\n");
    make_table();
    dump_table();
    return 0;
}
