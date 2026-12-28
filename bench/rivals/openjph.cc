#include <openjph/ojph_codestream.h>
#include <openjph/ojph_file.h>
#include <openjph/ojph_mem.h>
#include <openjph/ojph_params.h>
#include <openjph/ojph_version.h>

#include <cstdlib>
#include <exception>

#include "../bench.h"

#define TEXT_OF(x) #x
#define TEXT(x) TEXT_OF(x)

extern "C" const bench_codec bench_openjph;

static const char *version() {
    return TEXT(OPENJPH_VERSION_MAJOR) "." TEXT(OPENJPH_VERSION_MINOR) "." TEXT(OPENJPH_VERSION_PATCH);
}

static bench_status write_picture(const bench_task *task, bench_bytes *out) try {
    const bench_picture *picture = task->picture;
    ojph::codestream stream;
    ojph::param_siz size = stream.access_siz();
    size.set_image_extent(ojph::point(picture->width, picture->height));
    size.set_num_components(picture->channels);
    for (uint32_t c = 0; c < picture->channels; ++c) {
        size.set_component(c, ojph::point(1, 1), 8, false);
    }
    ojph::param_cod coding = stream.access_cod();
    coding.set_num_decomposition(5);
    coding.set_block_dims(64, 64);
    coding.set_color_transform(true);
    coding.set_reversible(true);
    stream.set_planar(false);
    auto *file = new ojph::mem_outfile;
    file->open();
    out->owner = file;
    out->release = [](bench_bytes *bytes) { delete static_cast<ojph::mem_outfile *>(bytes->owner); };
    stream.write_headers(file);
    ojph::ui32 component = 0;
    ojph::line_buf *line = stream.exchange(nullptr, component);
    /* The library takes rows of 32-bit samples and says which channel it wants next. */
    for (size_t i = 0; i < size_t{picture->height} * picture->channels; ++i) {
        size_t y = i / picture->channels;
        const uint8_t *from = picture->pixels + y * picture->width * picture->channels + component;
        for (size_t x = 0; x < picture->width; ++x) {
            line->i32[x] = from[x * picture->channels];
        }
        line = stream.exchange(line, component);
    }
    stream.flush();
    out->size = static_cast<size_t>(file->tell());
    out->data = const_cast<uint8_t *>(file->get_data());
    return BENCH_OK;
} catch (const std::exception &) {
    return BENCH_FAILED;
}

static bench_status read_picture(const bench_task *, const bench_bytes *file, bench_decoded *out) try {
    ojph::mem_infile input;
    ojph::codestream stream;
    input.open(file->data, file->size);
    stream.read_headers(&input);
    ojph::param_siz size = stream.access_siz();
    out->width = size.get_image_extent().x;
    out->height = size.get_image_extent().y;
    out->channels = size.get_num_components();
    stream.set_planar(false);
    stream.create();
    size_t row = size_t{out->width} * out->channels;
    out->pixels.size = row * out->height;
    out->pixels.data = static_cast<uint8_t *>(malloc(out->pixels.size));
    if (out->pixels.data == nullptr) {
        return BENCH_FAILED;
    }
    for (uint32_t y = 0; y < out->height; ++y) {
        for (uint32_t c = 0; c < out->channels; ++c) {
            ojph::ui32 component = 0;
            const int32_t *from = stream.pull(component)->i32;
            uint8_t *to = out->pixels.data + y * row + component;
            for (uint32_t x = 0; x < out->width; ++x) {
                to[size_t{x} * out->channels] = static_cast<uint8_t>(from[x]);
            }
        }
    }
    stream.close();
    return BENCH_OK;
} catch (const std::exception &) {
    return BENCH_FAILED;
}

const bench_codec bench_openjph = {
    .version = version,
    .revision = 2,
    .write_most = 1,
    .read_most = 1,
    .write = write_picture,
    .read = read_picture,
};
