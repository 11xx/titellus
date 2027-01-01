#include <string.h>

#include "check.h"
#include "damage_case.h"
#include "make_file.h"

/* For clang's libFuzzer, which looks for inputs that reach new code. Now and then it is given a new made file. */
enum {
    NEW_FILE_ONE_IN = 16,
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
size_t LLVMFuzzerCustomMutator(uint8_t *data, size_t size, size_t most, unsigned int seed);
size_t LLVMFuzzerMutate(uint8_t *data, size_t size, size_t most);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    (void)damage_case(data, size, (uint32_t)size * 2654435761U);
    return 0;
}

size_t LLVMFuzzerCustomMutator(uint8_t *data, size_t size, size_t most, unsigned int seed) {
    if (seed % NEW_FILE_ONE_IN != 0U) {
        return LLVMFuzzerMutate(data, size, most);
    }
    made_file f;
    const unsigned int kind = seed / NEW_FILE_ONE_IN % 4U;
    if (kind == 3U) {
        made_learned_open(seed, &f);
    } else {
        made_file_open(seed, (kind == 1U) ? 300U : 0U, &f);
    }
    const size_t taken = (f.size < most) ? f.size : most;
    memcpy(data, f.data, taken);
    made_file_close(&f);
    return taken;
}
