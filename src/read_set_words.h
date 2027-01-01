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

TARGET TIT_NUMBER_INLINE uint32_t ROWS(find)(uint64_t set) {
    return (uint32_t)__builtin_ctzll(set);
}
