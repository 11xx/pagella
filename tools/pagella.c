/* Writes PNG pictures again, smaller, and keeps all that they say beside their pixels. */
#include <stdlib.h>
#include <string.h>

#include <unistd.h>

#include "again.h"
#include "carry.h"
#include "files.h"
#include "pagella.h"

enum {
    USAGE = 2,
};

/* What all tasks share. Set before the threads start. */
static struct arguments {
    bool is_in_place, is_trial, replaces, is_read_often;
    uint32_t threads;
    const char *to;
} arguments;

static int print_usage(FILE *to) {
    (void)fputs("usage: pagella [-i | -o place] [-f] [-n] [-r] [-j threads] picture.png...\n"
                "writes each picture again with the same pixels, as picture-smaller.png if that is smaller\n"
                "-i replaces the pictures themselves, each once its new file has been read back\n"
                "-o is the folder for the new files, or the name of the only one; pictures that do not get smaller\n"
                "   are copied there as they are\n"
                "-f replaces other files that are there already\n"
                "-n writes nothing and says what would happen\n"
                "-r is for pictures that are read often: takes much longer, for smaller files\n"
                "- in the place of a file is the standard input or output; behind -- all are names of files\n",
                to);
    return USAGE;
}

/* Makes the new file. Null if that went well, or why the old one stays; it is a failure only if t says so. */
static const char *shrink(task *t, const buffer *old, buffer *out, char *dropped, size_t room) {
    buffer made = {0};
    bool is_left_alone = false;
    const char *why = write_again(old, t->threads, arguments.is_read_often, &made, &is_left_alone);
    if (why != NULL) {
        t->has_failed = !is_left_alone;
    } else {
        why = carry_over(old, &made, out, dropped, room);
        if (why == NULL && out->size < old->size && !are_same(old, out, t->threads)) {
            t->has_failed = true;
            why = "came back differently, and is left alone";
        }
    }
    pagella_free(made.data);
    return why;
}

static void run(task *t) {
    buffer old;
    buffer made = {0};
    struct stat was;
    char dropped[128] = "";
    const char *error = load_file(t->from, &old, &was);
    if (error != NULL) {
        fail(t, error);
        return;
    }
    const char *why = shrink(t, &old, &made, dropped, sizeof dropped);
    if (t->has_failed) {
        fail(t, why);
    } else {
        const bool is_better = why == NULL && made.size < old.size;
        t->before = old.size;
        t->after = is_better ? made.size : old.size;
        if (is_better) {
            say(t, "%zu bytes%s %zu, %.1f%% less%s%s", old.size, arguments.is_trial ? " would become" : " became",
                made.size, 100.0 - 100.0 * (double)made.size / (double)old.size,
                (dropped[0] != '\0') ? ", without " : "", dropped);
        } else {
            say(t, "%s", (why != NULL) ? why : "does not get smaller, and is left alone");
        }
        if (is_better || arguments.to != NULL) {
            const save_way way = arguments.is_in_place ? SAVE_IN_PLACE : arguments.replaces ? SAVE_OVER : SAVE_NEW;
            error = arguments.is_trial ? check_place(t->to, way, &was)
                                       : save_file(t->to, is_better ? &made : &old, way, &was);
            if (error != NULL) {
                fail(t, "");
                say(t, "%s %s", t->to, error);
            }
        }
    }
    free(made.data);
    free(old.data);
}

static bool parse_threads(const char *text, uint32_t *threads) {
    char *end = NULL;
    const unsigned long v = strtoul(text, &end, 10);
    *threads = (uint32_t)v;
    return text[0] >= '0' && text[0] <= '9' && *end == '\0' && v <= 1024U;
}

/* Returns where the names begin, or 0 if the call makes no sense. */
static int parse(int argc, char **argv) {
    for (int option; (option = getopt(argc, argv, "ifnro:j:")) != -1;) {
        switch (option) {
        case 'i':
            arguments.is_in_place = true;
            break;
        case 'f':
            arguments.replaces = true;
            break;
        case 'n':
            arguments.is_trial = true;
            break;
        case 'r':
            arguments.is_read_often = true;
            break;
        case 'o':
            arguments.to = optarg;
            break;
        case 'j':
            if (!parse_threads(optarg, &arguments.threads)) {
                return 0;
            }
            break;
        default:
            return 0;
        }
    }
    return (optind < argc && !(arguments.is_in_place && arguments.to != NULL)) ? optind : 0;
}

/* Finds out where the new files go. Returns null, or why they cannot. */
static const char *place_all(task *tasks, size_t count) {
    struct stat found;
    const bool is_folder = arguments.to != NULL && stat(arguments.to, &found) == 0 && S_ISDIR(found.st_mode);
    if (arguments.to != NULL && !is_folder && count > 1U) {
        return "-o has to be a folder for several pictures";
    }
    for (size_t i = 0; i < count; ++i) {
        task *t = &tasks[i];
        if (strcmp(t->from, "-") == 0 && (arguments.to == NULL || is_folder)) {
            return "a picture from the standard input needs -o and a name";
        }
        if (is_folder) {
            t->to = name_beside(t->from, arguments.to, "", "");
        } else if (arguments.to != NULL || arguments.is_in_place) {
            t->to = strdup((arguments.to != NULL) ? arguments.to : t->from);
        } else {
            t->to = name_beside(t->from, NULL, ".png", "-smaller.png");
        }
        if (t->to == NULL) {
            return "there is not enough memory";
        }
    }
    if (arguments.replaces && !arguments.is_in_place && strcmp(tasks[0].to, "-") != 0) {
        return (find_clash(tasks, count) != NULL) ? "with -f, one picture would replace another one of these" : NULL;
    }
    return NULL;
}

static void free_tasks(task *tasks, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        free(tasks[i].to);
    }
    free(tasks);
}

static void print_total(const task *tasks, size_t count, FILE *to) {
    uint64_t before = 0;
    uint64_t after = 0;
    for (size_t i = 0; i < count; ++i) {
        before += tasks[i].before;
        after += tasks[i].after;
    }
    if (count > 1U && before != 0U) {
        (void)fprintf(to, "all: %llu bytes %s %llu, %.1f%% less\n", (unsigned long long)before,
                      arguments.is_trial ? "would become" : "became", (unsigned long long)after,
                      100.0 - 100.0 * (double)after / (double)before);
    }
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        (void)print_usage(stdout);
        return 0;
    }
    const int first = parse(argc, argv);
    if (first == 0) {
        return print_usage(stderr);
    }
    const size_t count = (size_t)(argc - first);
    task *tasks = calloc(count, sizeof *tasks);
    if (tasks == NULL) {
        return 1;
    }
    for (size_t i = 0; i < count; ++i) {
        tasks[i].from = argv[(size_t)first + i];
    }
    const char *error = place_all(tasks, count);
    if (error != NULL) {
        (void)fprintf(stderr, "pagella: %s\n", error);
        free_tasks(tasks, count);
        return USAGE;
    }
    FILE *stream = (strcmp(tasks[0].to, "-") == 0) ? NULL : stdout; /* which may be taken by a picture */
    bool is_fine = run_tasks("pagella", tasks, count, arguments.threads, run, stream);
    if (stream != NULL) {
        print_total(tasks, count, stream);
        is_fine = fflush(stream) == 0 && ferror(stream) == 0 && is_fine;
    }
    free_tasks(tasks, count);
    return is_fine ? 0 : 1;
}
