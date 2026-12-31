/* What read_set_rows.h needs for sets of single words. */

TARGET TIT_NUMBER_INLINE uint64_t ROWS(load)(const uint64_t *from) {
    return *from;
}

TARGET TIT_NUMBER_INLINE void ROWS(store)(uint64_t *to, uint64_t set) {
    *to = set;
}

TARGET TIT_NUMBER_INLINE uint64_t ROWS(meet)(uint64_t a, uint64_t b) {
    return a & b;
}

TARGET TIT_NUMBER_INLINE uint32_t ROWS(find)(const uint64_t *set, uint32_t parts) {
    uint64_t any = set[0];
    uint32_t word = 0;
    for (uint32_t i = 1; i < parts; ++i) {
        any |= set[i];
        word = (set[i] != 0U) ? i : word;
    }
    return word * 64U + (uint32_t)__builtin_ctzll(any);
}
