#include "titellus.h"

const char *titellus_status_text(titellus_status status) {
    switch (status) {
    case TITELLUS_OK:
        return "No error.";
    case TITELLUS_NO_MEMORY:
        return "There is not enough memory.";
    case TITELLUS_BAD_ARGUMENT:
        return "An argument makes no sense.";
    case TITELLUS_TOO_LARGE:
        return "The picture is too large, or needs more memory than allowed.";
    case TITELLUS_SOURCE_FAILED:
        return "The rows of the picture could not be read.";
    case TITELLUS_SINK_FAILED:
        return "The file could not be written.";
    case TITELLUS_CANCELLED:
        return "The work was cancelled.";
    case TITELLUS_NOT_JXL:
        return "This is not a JPEG XL file.";
    case TITELLUS_CUT_OFF:
        return "The file ends too early.";
    case TITELLUS_DAMAGED:
        return "The file is damaged.";
    case TITELLUS_UNSUPPORTED:
        return "The file uses a part of JPEG XL that is not supported.";
    }
    return "Unknown status.";
}
