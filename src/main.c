#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <getopt.h>
#include <unistd.h>

#include "config.h"
#include "log.h"

#include "cJSON.h"

#include "psv.h"
#include "psv_json.h"

static const char* progname;

static char *getDefaultTableID(char *defaultTableID, size_t maxLen, unsigned int tablePosition) {
    snprintf(defaultTableID, maxLen, "table%d", tablePosition);
    return defaultTableID;
}

// Shared by both table-selection loops below: true if the given table is the
// one requested by -t/--table (pos_selector) or -i/--id (id_selector), or if
// neither selector is active (full dump mode).
static bool table_matches_selector(const PsvTable *table, unsigned int tally, int pos_selector, const char *id_selector) {
    if ((pos_selector > 0) && (pos_selector != (int) tally))
        return false;
    if ((id_selector != NULL) && (strcmp(table->id, id_selector) != 0))
        return false;
    return true;
}

// Prints one JSON line to output_stream for the given cJSON tree, or logs an
// error if cJSON failed to serialize it (e.g. allocation failure).
static void print_json_line(cJSON *json, FILE *output_stream, const char *what) {
    char *json_string = cJSON_PrintUnformatted(json);
    if (json_string == NULL) {
        log_error("Failed to serialize %s to JSON", what);
        return;
    }
    fprintf(output_stream, "%s\n", json_string);
    free(json_string);
}

// Returns true if the requested table (per pos_selector/id_selector) was found and printed.
static bool parse_table_to_json_from_stream(FILE* input_stream, FILE* output_stream, unsigned int *tallyCount, int pos_selector, char *id_selector, bool compact_mode) {
    char defaultTableID[PSV_TABLE_ID_MAX];
    PsvTable *table = NULL;
    bool found = false;

    while ((table = psv_parse_table(input_stream, getDefaultTableID(defaultTableID, PSV_TABLE_ID_MAX, *tallyCount + 1))) != NULL) {

        // Keep track of parsed tables position which is required for table positional selector to function correctly
        *tallyCount = *tallyCount + 1;

        if (!table_matches_selector(table, *tallyCount, pos_selector, id_selector)) {
            psv_free_table(&table);
            continue;
        }

        // Table Found, print it to output stream
        cJSON *table_json = compact_mode ? psv_json_create_table_rows(table) : psv_json_create_table_json(table);
        print_json_line(table_json, output_stream, "table");
        cJSON_Delete(table_json);

        // Release table memory
        psv_free_table(&table);

        found = true;

        // Check if in single table search mode
        if ((pos_selector > 0) || (id_selector != NULL)) {
            break;
        }

    }

    return found;
}

// Returns true if the requested table (per pos_selector/id_selector) was found and streamed.
static bool parse_singular_table_streaming_rows_to_json_from_stream(FILE* input_stream, FILE* output_stream, unsigned int *tallyCount, int pos_selector, char *id_selector, bool compact_mode) {

    if ((pos_selector == 0) && (id_selector == NULL)) {
        // Expecting to be in singular table search mode
        return false;
    }

    PsvTable *table = NULL;
    char defaultTableID[PSV_TABLE_ID_MAX];
    bool found = false;
    while ((table = psv_parse_table_header(input_stream, getDefaultTableID(defaultTableID, PSV_TABLE_ID_MAX, *tallyCount + 1))) != NULL) {

        // Keep track of parsed tables position which is required for table positional selector to function correctly
        *tallyCount = *tallyCount + 1;

        // Check if we found the table we are looking for
        if (!table_matches_selector(table, *tallyCount, pos_selector, id_selector)) {
            while (psv_parse_skip_table_row(input_stream, table)) {/* Skip Rows */};
            psv_free_table(&table);
            continue;
        }

        // Table found, start streaming out the rows
        found = true;
        PsvDataRow data_row = NULL;
        while ((data_row = psv_parse_table_row(input_stream, table)) != NULL) {
            // Row Found, print it to output stream
            cJSON *table_json = psv_json_create_table_single_row(table, data_row);
            print_json_line(table_json, output_stream, "row");
            cJSON_Delete(table_json);

            // Release row memory
            psv_parse_table_free_row(table, &data_row);
        }

        // Release table memory
        psv_free_table(&table);
        break;
    }

    return found;
}

// Returns true if the requested single table (per pos_selector/id_selector) was found; unused otherwise.
static bool parse_table_from_stream(FILE* input_stream, FILE* output_stream, unsigned int *tallyCount, int pos_selector, char *id_selector, bool compact_mode) {
    if (compact_mode && ((pos_selector > 0) || (id_selector != NULL))) {
        // When in compact row only mode and singular table mode, you don't need to wrap the rows with a json array
        // Also it gives us an opportunity to operate in streaming mode to process very very large PSV tables
        return parse_singular_table_streaming_rows_to_json_from_stream(input_stream, output_stream, tallyCount, pos_selector, id_selector, compact_mode);
    } else {
        // This is normal table by table streaming. Minimum optimisation for this mode as we don't know the number of tables etc...
        return parse_table_to_json_from_stream(input_stream, output_stream, tallyCount, pos_selector, id_selector, compact_mode);
    }
}

static void usage(int code) {
    FILE *f = (code == 0) ? stdout : stderr;
    fprintf(f,
        PACKAGE_NAME " - command-line Markdown to JSON converter\n"
        "Usage:\n"
        "\t%s [options] [--id <id>] [file...]\n\n"
        "psv reads Markdown documents from the input files or stdin and converts them to JSON format.\n\n"
        "Options:\n"
        "  -o, --output <file>     output JSON to the specified file\n"
        "  -i, --id <id>           specify the ID of a single table to output\n"
        "  -t, --table <pos>       specify the position of a single table to output (must be a positive integer)\n"
        "  -c, --compact           output only the rows\n"
        "  -h, --help              display this help message and exit\n"
        "  -v, --version           output version information and exit\n\n"
        "For more information, use '%s --help'.\n",
        progname, progname);
    exit(code);
}

// Print usage information
int main(int argc, char* argv[]) {
    progname = argv[0];

    bool compact_mode = false;

    int opt;
    int pos_selector = 0;
    char* id_selector = NULL;
    char* output_file = NULL;

#if 0
    log_set_level(LOG_DEBUG);
#else
    log_set_quiet(true);
#endif

    // Print usage information if ran in terminal without any arguments or piping
    if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && argc == 1) {
        usage(1);
    }

    static struct option long_options[] = {
        {"output",  required_argument, 0, 'o'},
        {"id",      required_argument, 0, 'i'},
        {"table",   required_argument, 0, 't'},
        {"compact", no_argument,       0, 'c'},
        {"help",    no_argument,       0, 'h'},
        {"version", no_argument,       0, 'v'},
        {"debug",   no_argument,       0, 'd'},
        {0, 0, 0, 0}
    };

    while ((opt = getopt_long(argc, argv, "o:i:t:chv", long_options, NULL)) != -1) {
        switch (opt) {
            case 'o':
                // Set output file
                output_file = optarg;
                break;
            case 'i':
                // ID based single table mode
                id_selector = optarg;
                break;
            case 't':
                // Table Position Single Table
                pos_selector = atoi(optarg);
                if (pos_selector <= 0) {
                    fprintf(stderr, "-t must be a positive integer\n");
                    usage(1);
                }
                break;
            case 'c':
                // Compact Output Mode
                compact_mode = true;
                break;
            case 'h':
                // Help / Usage
                usage(0);
                break;
            case 'v':
                // Version Print
                printf("%s-%s\n", PACKAGE_NAME, PACKAGE_VERSION);
                exit(0);
            case 'd':
                // Enable Debug Output
                log_set_level(LOG_DEBUG);
                log_set_quiet(false);
                break;
            case '?':
                // Unknown Argument
                usage(1);
                break;
            default:
                // No Argument
                usage(1);
        }
    }

    log_info("%s-%s", PACKAGE_NAME, PACKAGE_VERSION);

    // Prep output stream
    FILE* output_stream = stdout; // Default to stdout
    if (output_file) {
        output_stream = fopen(output_file, "w");
        if (!output_stream) {
            log_error("Error: Cannot open file '%s' for writing.", output_file);
            exit(1);
        }
    }

    // Process input files
    unsigned int tallyCount = 0;
    if (optind < argc) {
        for (int i = optind; i < argc; i++) {
            const char *file_path = argv[i];

            log_info("Processing %s", file_path);

            FILE* input_file = fopen(file_path, "r");
            if (!input_file) {
                log_error("Error: Cannot open file '%s' for reading.", file_path);
                exit(1);
            }

            bool found = parse_table_from_stream(input_file, output_stream, &tallyCount, pos_selector, id_selector, compact_mode);

            fclose(input_file);

            // In single table search mode, only stop scanning further files once the
            // requested table has actually been found (not merely once any table has
            // been seen, which would wrongly skip files after the first non-matching one).
            if (found && ((pos_selector > 0) || (id_selector != NULL))) {
                break;
            }
        }
    } else {
        // No input files provided, read from stdin
        log_info("Processing stdin");
        parse_table_from_stream(stdin, output_stream, &tallyCount, pos_selector, id_selector, compact_mode);
    }

    if (output_file) {
        fclose(output_stream);
    }

    return 0;
}