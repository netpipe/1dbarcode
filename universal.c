/*
 * barcode_universal.c - Single-file pure C Barcode Reader/Writer
 * Supports: ITF-14 (Logistics), EAN-13 (Retail), EAN-8 (Small Retail), UPC-A (North America)
 *
 * Dependencies: stb_image.h, stb_image_write.h (Public Domain single-header libs)
 * Platforms:    Linux, Mac, Windows (Pure C99, no external dependencies)
 *
 * Compile (GCC/Clang): gcc barcode_universal.c -o barcode -lm
 * Compile (MSVC):      cl barcode_universal.c /link user32.lib
 */

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <ctype.h>
// ============================================================
// Code 39 + Code 128 support
// ============================================================
static int otsu_threshold(const uint8_t* gray, int w, int h);

#include <limits.h>

#define BARCODE_MAX_RUNS 4096

typedef struct {
    int runs[BARCODE_MAX_RUNS];
    int num_runs;
    int first_is_black;
} Runline;

static int run_is_black(int first_is_black, int idx)
{
    if (first_is_black) return (idx % 2 == 0);
    return (idx % 2 == 1);
}

static int extract_runline(const uint8_t* gray, int w, int h, int y, int thresh, Runline* rl)
{
    int row_start = y * w;
    int current_color = (gray[row_start] < thresh) ? 1 : 0; // 1 = black
    int run_len = 0;

    rl->first_is_black = current_color;
    rl->num_runs = 0;

    for (int x = 0; x < w; x++) {
        int color = (gray[row_start + x] < thresh) ? 1 : 0;
        if (color == current_color) {
            run_len++;
        } else {
            if (rl->num_runs < BARCODE_MAX_RUNS)
                rl->runs[rl->num_runs++] = run_len;

            current_color = color;
            run_len = 1;
        }
    }

    if (rl->num_runs < BARCODE_MAX_RUNS)
        rl->runs[rl->num_runs++] = run_len;

    return rl->num_runs > 0;
}

static char* barcode_strdup(const char* s)
{
    size_t n = strlen(s) + 1;
    char* p = (char*)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

// ============================================================
// Code 39
// ============================================================

static char code39_table[44][10];
static int code39_table_ready = 0;

// Order matters: indices 0..43
static const char code39_chars[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-. $/+%*";

static void make_code39_pattern(int base, int group, char out[10])
{
    // base 1..10 -> two wide bars pattern
    static const char* bars_by_base[11] = {
        "",
        "WNNNW", // 1
        "NWNNW", // 2
        "WWNNN", // 3
        "NNWNW", // 4
        "WNWNN", // 5
        "NWWNN", // 6
        "NNNWW", // 7
        "WNNWN", // 8
        "NWNWN", // 9
        "NNWWN"  // 10
    };

    int space_idx;
    if (group == 30) space_idx = 0;       // U-Z, - . space, *
    else if (group == 0) space_idx = 1;   // digits
    else if (group == 10) space_idx = 2;  // A-J
    else space_idx = 3;                   // K-T

    char spaces[5] = "NNNN";
    spaces[space_idx] = 'W';

    const char* bars = bars_by_base[base];

    int k = 0;
    for (int i = 0; i < 5; i++) {
        out[k++] = bars[i];       // bar
        if (i < 4) out[k++] = spaces[i]; // space
    }
    out[9] = '\0';
}

static void code39_build_table(void)
{
    if (code39_table_ready) return;

    // Values 0..38
    for (int v = 0; v <= 38; v++) {
        int group, base;

        if (v <= 9) {
            group = 0;
            base = (v == 0) ? 10 : v;
        } else if (v <= 19) {
            group = 10;
            base = v - 9;
        } else if (v <= 29) {
            group = 20;
            base = v - 19;
        } else {
            group = 30;
            base = v - 29;
        }

        make_code39_pattern(base, group, code39_table[v]);
    }

    // Special characters: $ / + %
    // All bars narrow, three wide spaces, one narrow space.
    strcpy(code39_table[39], "NWNWNWNNN"); // $
    strcpy(code39_table[40], "NWNWNNNWN"); // /
    strcpy(code39_table[41], "NWNNNWNWN"); // +
    strcpy(code39_table[42], "NNNWNWNWN"); // %

    // Start/stop '*'
    make_code39_pattern(10, 30, code39_table[43]);

    code39_table_ready = 1;
}

static int code39_char_index(char c)
{
    const char* p = strchr(code39_chars, c);
    if (!p || c == '*') return -1;
    return (int)(p - code39_chars);
}

static int draw_code39_symbol(
    uint8_t* img,
    int img_w,
    int img_h,
    int x,
    int narrow_px,
    int wide_px,
    const char* pattern
) {
    int xx = x;

    for (int i = 0; i < 9; i++) {
        int w = (pattern[i] == 'W') ? wide_px : narrow_px;

        if ((i % 2) == 0) { // bar
            for (int py = 0; py < img_h; py++) {
                for (int px = 0; px < w; px++) {
                    img[py * img_w + xx + px] = 0;
                }
            }
        }

        xx += w;
    }

    return xx;
}

int encode_code39(const char* text, const char* output_filename, int narrow_px)
{
    code39_build_table();

    int len = (int)strlen(text);
    if (len == 0 || len > 1000) {
        printf("Error: Code 39 text empty or too long.\n");
        return 0;
    }

    char* clean = (char*)malloc(len + 1);
    if (!clean) return 0;

    // Code 39 is uppercase; convert lowercase to uppercase.
    for (int i = 0; i < len; i++) {
        unsigned char uc = (unsigned char)text[i];
        if (uc >= 'a' && uc <= 'z') clean[i] = (char)(uc - 'a' + 'A');
        else clean[i] = (char)uc;
    }
    clean[len] = '\0';

    for (int i = 0; i < len; i++) {
        if (code39_char_index(clean[i]) < 0) {
            printf("Error: Code 39 cannot encode character '%c'.\n", clean[i]);
            free(clean);
            return 0;
        }
    }

    int nchars = len + 2; // start + data + stop
    int total_modules = 20 + nchars * 15 + (nchars - 1);
    int width = total_modules * narrow_px;
    int height = 100;
    int wide_px = narrow_px * 3;

    uint8_t* img = (uint8_t*)malloc(width * height);
    if (!img) {
        free(clean);
        return 0;
    }

    memset(img, 255, width * height);

    int x = 10 * narrow_px;

    // Start
    x = draw_code39_symbol(img, width, height, x, narrow_px, wide_px, code39_table[43]);
    x += narrow_px; // intercharacter gap

    // Data
    for (int i = 0; i < len; i++) {
        int idx = code39_char_index(clean[i]);
        x = draw_code39_symbol(img, width, height, x, narrow_px, wide_px, code39_table[idx]);
        x += narrow_px; // intercharacter gap
    }

    // Stop
    x = draw_code39_symbol(img, width, height, x, narrow_px, wide_px, code39_table[43]);

    stbi_write_png(output_filename, width, height, 1, img, width);

    free(img);
    free(clean);

    printf("Encoded Code 39 to %s\n", output_filename);
    return 1;
}

static int code39_match_char(const int* runs, char* out_char)
{
    code39_build_table();

    int sorted[9];
    for (int i = 0; i < 9; i++) sorted[i] = runs[i];

    // Insertion sort
    for (int i = 1; i < 9; i++) {
        int key = sorted[i];
        int j = i - 1;
        while (j >= 0 && sorted[j] > key) {
            sorted[j + 1] = sorted[j];
            j--;
        }
        sorted[j + 1] = key;
    }

    int narrow_sum = 0;
    for (int i = 0; i < 6; i++) narrow_sum += sorted[i];

    int wide_sum = 0;
    for (int i = 6; i < 9; i++) wide_sum += sorted[i];

    if (narrow_sum <= 0 || wide_sum <= 0) return -1;

    // Require wide elements to be meaningfully wider than narrow elements.
    if (4 * wide_sum <= 3 * narrow_sum) return -1;

    int narrow_unit = (narrow_sum + 3) / 6;
    int wide_unit = (wide_sum + 1) / 3;
    int total = narrow_sum + wide_sum;

    int best = -1;
    int best_err = INT_MAX;

    for (int idx = 0; idx < 44; idx++) {
        int err = 0;

        for (int i = 0; i < 9; i++) {
            int expected = (code39_table[idx][i] == 'W') ? wide_unit : narrow_unit;
            err += abs(runs[i] - expected);
        }

        if (err < best_err) {
            best_err = err;
            best = idx;
        }
    }

    if (best >= 0 && best_err <= total / 3) {
        if (out_char) *out_char = code39_chars[best];
        return best;
    }

    return -1;
}

char* decode_code39(const char* image_filename)
{
    int w, h, c;
    uint8_t* gray = stbi_load(image_filename, &w, &h, &c, 1);
    if (!gray) return NULL;

    int thresh = otsu_threshold(gray, w, h);

    for (int y = h / 3; y < 2 * (h / 3); y++) {
        Runline rl;
        if (!extract_runline(gray, w, h, y, thresh, &rl)) continue;

        int idx = -1;

        // Find start '*'
        for (int i = 0; i + 9 <= rl.num_runs; i++) {
            if (!run_is_black(rl.first_is_black, i)) continue;

            char ch;
            int match = code39_match_char(&rl.runs[i], &ch);
            if (match == 43 && ch == '*') {
                idx = i + 9;
                break;
            }
        }

        if (idx < 0) continue;

        // Skip intercharacter gap after start
        if (idx < rl.num_runs && !run_is_black(rl.first_is_black, idx))
            idx++;

        char out[1024];
        int oi = 0;
        int stop_found = 0;

        while (idx + 9 <= rl.num_runs) {
            if (!run_is_black(rl.first_is_black, idx)) break;

            char ch;
            int match = code39_match_char(&rl.runs[idx], &ch);
            if (match < 0) break;

            if (match == 43) { // stop '*'
                stop_found = 1;
                break;
            }

            if (oi < (int)sizeof(out) - 1)
                out[oi++] = ch;

            idx += 9;

            // Skip intercharacter gap
            if (idx < rl.num_runs && !run_is_black(rl.first_is_black, idx))
                idx++;
        }

        if (stop_found) {
            out[oi] = '\0';
            stbi_image_free(gray);
            return barcode_strdup(out);
        }
    }

    stbi_image_free(gray);
    return NULL;
}

// ============================================================
// Code 128
// ============================================================

// Code 128 patterns.
// Values 0..102 are data/control characters.
// 103 = START A, 104 = START B, 105 = START C.
// 106 = STOP, special 7-element pattern.
static const char* code128_patterns[107] = {
    "212222", "222122", "222221", "121223", "121322", "131222", "122213",
    "122312", "132212", "221213", "221312", "231212", "112232", "122132",
    "122231", "113222", "123122", "123221", "223211", "221132", "221231",
    "213212", "223112", "312131", "311222", "321122", "321221", "312212",
    "322112", "322211", "212123", "212321", "232121", "111323", "131123",
    "131321", "112313", "132113", "132311", "211313", "231113", "231311",
    "112133", "112331", "132131", "113123", "113321", "133121", "313121",
    "211331", "231131", "213113", "213311", "213131", "311123", "311321",
    "331121", "312113", "312311", "332111", "314111", "221411", "431111",
    "111224", "111422", "121124", "121421", "141122", "141221", "112214",
    "112412", "122114", "122411", "142112", "142211", "241211", "221114",
    "413111", "241112", "134111", "111242", "121142", "121241", "114212",
    "124112", "124211", "411212", "421112", "421211", "212141", "214121",
    "412121", "111143", "111341", "131141", "114113", "114311", "411113",
    "411311", "113141", "114131", "311141", "411131", "211412", "211214",
    "211232", "2331112"
};

static int draw_width_pattern(
    uint8_t* img,
    int img_w,
    int img_h,
    int x,
    int module_px,
    const char* pattern
) {
    int xx = x;
    int len = (int)strlen(pattern);

    for (int i = 0; i < len; i++) {
        int w = (pattern[i] - '0') * module_px;

        if ((i % 2) == 0) { // bar
            for (int py = 0; py < img_h; py++) {
                for (int px = 0; px < w; px++) {
                    img[py * img_w + xx + px] = 0;
                }
            }
        }

        xx += w;
    }

    return xx;
}

int encode_code128(const char* text, const char* output_filename, int module_px)
{
    int len = (int)strlen(text);
    if (len == 0 || len > 1000) {
        printf("Error: Code 128 text empty or too long.\n");
        return 0;
    }

    int values[1024];
    int n = 0;

    int all_digits = 1;
    for (int i = 0; i < len; i++) {
        if (!isdigit((unsigned char)text[i])) {
            all_digits = 0;
            break;
        }
    }

    // Simple auto encoding:
    // Even-length all-numeric -> Code C
    // Otherwise -> Code B
    if (all_digits && (len % 2 == 0)) {
        values[n++] = 105; // START C

        for (int i = 0; i < len; i += 2) {
            int pair = (text[i] - '0') * 10 + (text[i + 1] - '0');
            values[n++] = pair;
        }
    } else {
        values[n++] = 104; // START B

        for (int i = 0; i < len; i++) {
            unsigned char uc = (unsigned char)text[i];
            if (uc < 32 || uc > 127) {
                printf("Error: Code 128B supports ASCII 32..127.\n");
                return 0;
            }

            values[n++] = uc - 32;
        }
    }

    int sum = values[0];
    for (int i = 1; i < n; i++) {
        sum += i * values[i];
    }

    int check = sum % 103;
    values[n++] = check;

    // Quiet zones + symbols + stop
    int width_modules = 20 + n * 11 + 13;
    int width = width_modules * module_px;
    int height = 100;

    uint8_t* img = (uint8_t*)malloc(width * height);
    if (!img) return 0;

    memset(img, 255, width * height);

    int x = 10 * module_px;

    for (int i = 0; i < n; i++) {
        x = draw_width_pattern(img, width, height, x, module_px, code128_patterns[values[i]]);
    }

    // Stop
    x = draw_width_pattern(img, width, height, x, module_px, code128_patterns[106]);

    stbi_write_png(output_filename, width, height, 1, img, width);

    free(img);

    printf("Encoded Code 128 to %s\n", output_filename);
    return 1;
}

static int sum_runs(const int* runs, int n)
{
    int s = 0;
    for (int i = 0; i < n; i++) s += runs[i];
    return s;
}

static int match_width_pattern(const int* runs, const char* pattern, int total_modules)
{
    int len = (int)strlen(pattern);
    int actual_sum = sum_runs(runs, len);

    int err = 0;

    for (int i = 0; i < len; i++) {
        int digit = pattern[i] - '0';
        int expected = (digit * actual_sum + total_modules / 2) / total_modules;
        err += abs(runs[i] - expected);
    }

    return err;
}

static int code128_match_start(const int* runs)
{
    int best = -1;
    int best_err = INT_MAX;

    for (int v = 103; v <= 105; v++) {
        int err = match_width_pattern(runs, code128_patterns[v], 11);
        if (err < best_err) {
            best_err = err;
            best = v;
        }
    }

    int s = sum_runs(runs, 6);
    if (best_err <= s / 3) return best;

    return -1;
}

static int code128_match_value(const int* runs)
{
    int best = -1;
    int best_err = INT_MAX;

    for (int v = 0; v <= 102; v++) {
        int err = match_width_pattern(runs, code128_patterns[v], 11);
        if (err < best_err) {
            best_err = err;
            best = v;
        }
    }

    int s = sum_runs(runs, 6);
    if (best_err <= s / 3) return best;

    return -1;
}

static int code128_match_stop(const int* runs)
{
    int err = match_width_pattern(runs, code128_patterns[106], 13);
    int s = sum_runs(runs, 7);
    return err <= (s / 3);
}

static int decode_code128_values(const int* values, int count, char* out, int out_size)
{
    if (count < 3) return 0;

    int current;
    if (values[0] == 103) current = 'A';
    else if (values[0] == 104) current = 'B';
    else if (values[0] == 105) current = 'C';
    else return 0;

    int oi = 0;
    int shift = 0;

    // values[0] = start
    // values[count - 1] = check character
    for (int i = 1; i < count - 1; i++) {
        int v = values[i];

        if (current != 'C') {
            // Code A / B control values
            if (v == 96 || v == 97) {
                // FNC3 / FNC2: ignore for plain text
                shift = 0;
                continue;
            }

            if (v == 98) {
                // SHIFT
                shift = 1;
                continue;
            }

            if (v == 99) {
                current = 'C';
                shift = 0;
                continue;
            }

            if (v == 100) {
                if (current == 'A') current = 'B';
                // In Code B this is FNC4; ignore
                shift = 0;
                continue;
            }

            if (v == 101) {
                if (current == 'B') current = 'A';
                // In Code A this is FNC4; ignore
                shift = 0;
                continue;
            }

            if (v == 102) {
                // FNC1: ignore for plain text
                shift = 0;
                continue;
            }

            if (v < 0 || v > 95) return 0;

            int set = current;
            if (shift) {
                set = (current == 'A') ? 'B' : 'A';
                shift = 0;
            }

            if (oi >= out_size - 2) break;

            if (set == 'B') {
                out[oi++] = (char)(v + 32);
            } else {
                if (v <= 63) out[oi++] = (char)(v + 32);
                else out[oi++] = (char)(v - 64);
            }
        } else {
            // Code C
            if (v == 100) {
                current = 'B';
                shift = 0;
                continue;
            }

            if (v == 101) {
                current = 'A';
                shift = 0;
                continue;
            }

            if (v == 102) {
                // FNC1: ignore for plain text
                shift = 0;
                continue;
            }

            if (v < 0 || v > 99) return 0;

            if (oi >= out_size - 3) break;

            out[oi++] = (char)('0' + (v / 10));
            out[oi++] = (char)('0' + (v % 10));
        }
    }

    out[oi] = '\0';
    return 1;
}

char* decode_code128(const char* image_filename)
{
    int w, h, c;
    uint8_t* gray = stbi_load(image_filename, &w, &h, &c, 1);
    if (!gray) return NULL;

    int thresh = otsu_threshold(gray, w, h);

    for (int y = h / 3; y < 2 * (h / 3); y++) {
        Runline rl;
        if (!extract_runline(gray, w, h, y, thresh, &rl)) continue;

        for (int i = 0; i + 6 <= rl.num_runs; i++) {
            if (!run_is_black(rl.first_is_black, i)) continue;

            int start = code128_match_start(&rl.runs[i]);
            if (start < 0) continue;

            int values[1024];
            int vc = 0;

            values[vc++] = start;

            int idx = i + 6;
            int stop_found = 0;

            while (idx < rl.num_runs) {
                // Try stop first
                if (idx + 7 <= rl.num_runs &&
                    run_is_black(rl.first_is_black, idx) &&
                    code128_match_stop(&rl.runs[idx])) {
                    stop_found = 1;
                    break;
                }

                if (idx + 6 > rl.num_runs) break;
                if (!run_is_black(rl.first_is_black, idx)) break;

                int val = code128_match_value(&rl.runs[idx]);
                if (val < 0) break;

                if (vc < 1024) values[vc++] = val;
                else break;

                idx += 6;
            }

            if (!stop_found || vc < 3) continue;

            // Verify checksum
            int sum = values[0];
            for (int p = 1; p < vc - 1; p++) {
                sum += p * values[p];
            }

            if ((sum % 103) != values[vc - 1]) continue;

            char out[2048];
            if (decode_code128_values(values, vc, out, sizeof(out))) {
                stbi_image_free(gray);
                return barcode_strdup(out);
            }
        }
    }

    stbi_image_free(gray);
    return NULL;
}

// --- 1. Encoding Tables ---
// ITF-14 Patterns (Weights: 1, 2, 4, 7, 0. Sum=11 is 0. 'W'=Wide, 'N'=Narrow)
static const char* itf_patterns[10] = {
    "NNWWN", "WNNNW", "NWNNW", "WWNNN", "NNWNW",
    "WNWNN", "NWWNN", "NNNWW", "WNNWN", "NWNWN"
};

// EAN/UPC Bit Patterns (7 modules each)
static const char* l_codes[10] = { // Left, Odd Parity
    "0001101", "0011001", "0010011", "0111101", "0100011",
    "0110001", "0101111", "0111011", "0110111", "0001011"
};
static const char* g_codes[10] = { // Left, Even Parity
    "0100111", "0110011", "0011011", "0100001", "0011101",
    "0111001", "0000101", "0010001", "0001001", "0010111"
};
static const char* r_codes[10] = { // Right (Complement of L)
    "1110010", "1100110", "1101100", "1000010", "1011100",
    "1001110", "1010000", "1000100", "1001000", "1110100"
};
static const char* ean13_parity[10] = { // First digit determines L/G pattern for next 6 digits
    "LLLLLL", "LLGLGG", "LLGGLG", "LLGGGL", "LGLLGG",
    "LGGLLG", "LGGGLL", "LGLGLG", "LGLGGL", "LGGLGL"
};

// --- 2. Helper Functions ---
static int otsu_threshold(const uint8_t* gray, int w, int h) {
    int hist[256] = {0};
    for (int i = 0; i < w * h; i++) hist[gray[i]]++;
    int total = w * h; float sum = 0, sumB = 0, varMax = 0;
    int wB = 0, wF = 0, threshold = 128;
    for (int i = 0; i < 256; i++) sum += i * hist[i];
    for (int t = 0; t < 256; t++) {
        wB += hist[t]; if (wB == 0) continue;
        wF = total - wB; if (wF == 0) break;
        sumB += (float)(t * hist[t]);
        float varBetween = (float)wB * (float)wF * (sumB / wB - (sum - sumB) / wF) * (sumB / wB - (sum - sumB) / wF);
        if (varBetween > varMax) { varMax = varBetween; threshold = t; }
    }
    return threshold;
}

int gs1_check_digit(const char* digits, int len) {
    int sum = 0, weight = (len % 2 == 0) ? 1 : 3;
    for (int i = 0; i < len; i++) {
        sum += (digits[i] - '0') * weight;
        weight = (weight == 1) ? 3 : 1;
    }
    return (10 - (sum % 10)) % 10;
}

int get_runs_from_code(const char* code, int* runs) {
    int num_runs = 0; char current = code[0]; int count = 1;
    for (int i = 1; i < 7; i++) {
        if (code[i] == current) count++;
        else { runs[num_runs++] = count; current = code[i]; count = 1; }
    }
    runs[num_runs++] = count; return num_runs;
}

int match_code(int* actual_runs, const char* code) {
    int expected[4], num_runs = get_runs_from_code(code, expected);
    if (num_runs != 4) return 999999;
    int total_actual = actual_runs[0] + actual_runs[1] + actual_runs[2] + actual_runs[3];
    int error = 0;
    for (int i = 0; i < 4; i++) {
        int exp_scaled = (expected[i] * total_actual + 3) / 7;
        error += abs(actual_runs[i] - exp_scaled);
    }
    return error;
}

// --- 3. ENCODERS ---
int encode_itf(const char* text, const char* output_filename, int narrow_px) {
    int len = strlen(text);
    if (len % 2 != 0) { printf("Error: ITF requires an even number of digits.\n"); return 0; }
    for (int i = 0; i < len; i++) if (!isdigit(text[i])) { printf("Error: ITF only supports digits.\n"); return 0; }

    int wide_px = narrow_px * 3, height = 100, total_width_px = 20 * narrow_px;
    for (int i = 0; i < 4; i++) total_width_px += narrow_px; // Start
    for (int i = 0; i < len; i += 2) {
        for (int j = 0; j < 5; j++) {
            total_width_px += (itf_patterns[text[i]-'0'][j] == 'W') ? wide_px : narrow_px;
            total_width_px += (itf_patterns[text[i+1]-'0'][j] == 'W') ? wide_px : narrow_px;
        }
    }
    total_width_px += wide_px + 2 * narrow_px + 20 * narrow_px; // Stop + Quiet

    uint8_t* img = (uint8_t*)malloc(total_width_px * height);
    memset(img, 255, total_width_px * height);
    int x = 10 * narrow_px;

    for (int i = 0; i < 4; i++) {
        if (i % 2 == 0) for (int py = 0; py < height; py++) for (int px = 0; px < narrow_px; px++) img[py * total_width_px + x + px] = 0;
        x += narrow_px;
    }
    for (int i = 0; i < len; i += 2) {
        const char* bars = itf_patterns[text[i] - '0'], * spaces = itf_patterns[text[i+1] - '0'];
        for (int j = 0; j < 5; j++) {
            int w_bar = (bars[j] == 'W') ? wide_px : narrow_px;
            int w_space = (spaces[j] == 'W') ? wide_px : narrow_px;
            for (int py = 0; py < height; py++) for (int px = 0; px < w_bar; px++) img[py * total_width_px + x + px] = 0;
            x += w_bar + w_space;
        }
    }
    int stop_widths[3] = {wide_px, narrow_px, narrow_px};
    for (int i = 0; i < 3; i++) {
        if (i % 2 == 0) for (int py = 0; py < height; py++) for (int px = 0; px < stop_widths[i]; px++) img[py * total_width_px + x + px] = 0;
        x += stop_widths[i];
    }
    stbi_write_png(output_filename, total_width_px, height, 1, img, total_width_px);
    free(img); printf("Encoded ITF to %s\n", output_filename); return 1;
}

void build_ean_pattern(const char* digits, int len, char* out_bits) {
    int pos = 0;
    strcpy(out_bits + pos, "101"); pos += 3; // Start Guard
    if (len == 8) {
        for (int i = 0; i < 4; i++) { strcpy(out_bits + pos, l_codes[digits[i] - '0']); pos += 7; }
        strcpy(out_bits + pos, "01010"); pos += 5; // Center Guard
        for (int i = 4; i < 8; i++) { strcpy(out_bits + pos, r_codes[digits[i] - '0']); pos += 7; }
    } else {
        int first_digit = digits[0] - '0';
        const char* parity = ean13_parity[first_digit];
        for (int i = 0; i < 6; i++) {
            int d = digits[i+1] - '0';
            strcpy(out_bits + pos, (parity[i] == 'L') ? l_codes[d] : g_codes[d]); pos += 7;
        }
        strcpy(out_bits + pos, "01010"); pos += 5;
        for (int i = 7; i < 13; i++) { strcpy(out_bits + pos, r_codes[digits[i] - '0']); pos += 7; }
    }
    strcpy(out_bits + pos, "101"); pos += 3; // End Guard
    out_bits[pos] = '\0';
}

int encode_ean(const char* text, const char* output_filename, int module_px) {
    int len = strlen(text); char full_code[16]; strcpy(full_code, text);
    int target_len = 0;
    if (len == 7 || len == 8) target_len = 8;
    else if (len == 11 || len == 12) { target_len = 13; char temp[16]; strcpy(temp, full_code); full_code[0] = '0'; strcpy(full_code + 1, temp); len++; }
    else if (len == 12 || len == 13) target_len = 13;
    else { printf("Error: Invalid length for EAN/UPC.\n"); return 0; }

    if (len == target_len - 1) {
        int check = gs1_check_digit(full_code, len);
        full_code[len] = '0' + check; full_code[len+1] = '\0'; len++;
    } else if (gs1_check_digit(full_code, len - 1) != (full_code[len-1] - '0')) {
        printf("Error: Check digit mismatch.\n"); return 0;
    }

    char bits[128]; build_ean_pattern(full_code, len, bits);
    int width = strlen(bits) * module_px + 20 * module_px, height = 100;
    uint8_t* img = (uint8_t*)malloc(width * height); memset(img, 255, width * height);
    int x = 10 * module_px;
    for (int i = 0; i < strlen(bits); i++) {
        if (bits[i] == '1') for (int py = 0; py < height; py++) for (int px = 0; px < module_px; px++) img[py * width + x + px] = 0;
        x += module_px;
    }
    stbi_write_png(output_filename, width, height, 1, img, width);
    free(img); printf("Encoded EAN/UPC %s to %s\n", full_code, output_filename); return 1;
}

// --- 4. DECODERS ---
char* decode_itf(const char* image_filename) {
    int w, h, c; uint8_t* rgb = stbi_load(image_filename, &w, &h, &c, 1); if (!rgb) return NULL;
    int thresh = otsu_threshold(rgb, w, h);
    for (int y = h / 3; y < 2 * (h / 3); y++) {
        int row_start = y * w, runs[2048], num_runs = 0;
        int current_color = (rgb[row_start] < thresh) ? 1 : 0, run_len = 0;
        for (int x = 0; x < w; x++) {
            int color = (rgb[row_start + x] < thresh) ? 1 : 0;
            if (color == current_color) run_len++;
            else { if (num_runs < 2048) runs[num_runs++] = run_len; current_color = color; run_len = 1; }
        }
        if (num_runs < 2048) runs[num_runs++] = run_len;

        int start_idx = -1;
        for (int i = 0; i < num_runs - 4; i++) {
            if (i % 2 != 0) continue;
            int avg = (runs[i] + runs[i+1] + runs[i+2] + runs[i+3]) / 4, is_start = 1;
            for (int j = 0; j < 4; j++) if (abs(runs[i+j] - avg) > avg * 0.5) is_start = 0;
            if (is_start) { start_idx = i + 4; break; }
        }
        if (start_idx == -1 || start_idx >= num_runs - 3) continue;

        char result[256] = {0}; int res_idx = 0, idx = start_idx;
        while (idx + 10 <= num_runs - 3) {
            int bar_runs[5], space_runs[5], sum_bars = 0, sum_spaces = 0;
            for (int j = 0; j < 5; j++) {
                bar_runs[j] = runs[idx + j * 2]; space_runs[j] = runs[idx + j * 2 + 1];
                sum_bars += bar_runs[j]; sum_spaces += space_runs[j];
            }
            int thresh_bars = sum_bars / 3, thresh_spaces = sum_spaces / 3;
            int val1 = -1, val2 = -1;
            for (int d = 0; d < 10; d++) {
                int match = 1; for (int j = 0; j < 5; j++) if ((bar_runs[j] > thresh_bars) != (itf_patterns[d][j] == 'W')) { match = 0; break; }
                if (match) { val1 = d; break; }
            }
            for (int d = 0; d < 10; d++) {
                int match = 1; for (int j = 0; j < 5; j++) if ((space_runs[j] > thresh_spaces) != (itf_patterns[d][j] == 'W')) { match = 0; break; }
                if (match) { val2 = d; break; }
            }
            if (val1 == -1 || val2 == -1) break;
            result[res_idx++] = '0' + val1; result[res_idx++] = '0' + val2; idx += 10;
        }
        stbi_image_free(rgb);
        if (res_idx > 0) { char* out = (char*)malloc(res_idx + 1); strcpy(out, result); return out; }
    }
    stbi_image_free(rgb); return NULL;
}

char* decode_ean(const char* image_filename) {
    int w, h, c; uint8_t* rgb = stbi_load(image_filename, &w, &h, &c, 1); if (!rgb) return NULL;
    int thresh = otsu_threshold(rgb, w, h);
    for (int y = h / 3; y < 2 * (h / 3); y++) {
        int row_start = y * w, runs[2048], num_runs = 0;
        int current_color = (rgb[row_start] < thresh) ? 1 : 0, run_len = 0;
        for (int x = 0; x < w; x++) {
            int color = (rgb[row_start + x] < thresh) ? 1 : 0;
            if (color == current_color) run_len++;
            else { if (num_runs < 2048) runs[num_runs++] = run_len; current_color = color; run_len = 1; }
        }
        if (num_runs < 2048) runs[num_runs++] = run_len;

        int start_idx = -1;
        for (int i = 0; i < num_runs - 3; i++) {
            if (i % 2 != 0) continue;
            int avg = (runs[i] + runs[i+1] + runs[i+2]) / 3, is_start = 1;
            for (int j = 0; j < 3; j++) if (abs(runs[i+j] - avg) > avg * 0.5) is_start = 0;
            if (is_start) { start_idx = i + 3; break; }
        }
        if (start_idx == -1) continue;

        int idx = start_idx, is_ean8 = 0, left_digits = 6;
        char decoded[16] = {0}, parities[8] = {0};

        for (int i = 0; i < 6; i++) {
            if (i == 4) {
                int avg = (runs[idx] + runs[idx+1] + runs[idx+2] + runs[idx+3] + runs[idx+4]) / 5, is_center = 1;
                for (int j = 0; j < 5; j++) if (abs(runs[idx+j] - avg) > avg * 0.5) is_center = 0;
                if (is_center) { is_ean8 = 1; left_digits = 4; break; }
            }
            int best_d = -1, best_err = 999999; char best_p = ' ';
            for (int d = 0; d < 10; d++) {
                int err = match_code(&runs[idx], l_codes[d]);
                if (err < best_err) { best_err = err; best_d = d; best_p = 'L'; }
            }
            for (int d = 0; d < 10; d++) {
                int err = match_code(&runs[idx], g_codes[d]);
                if (err < best_err) { best_err = err; best_d = d; best_p = 'G'; }
            }
            if (best_d == -1 || best_err > 50) break;
            decoded[i] = '0' + best_d; parities[i] = best_p; idx += 4;
        }
        if (!is_ean8) {
            int avg = (runs[idx] + runs[idx+1] + runs[idx+2] + runs[idx+3] + runs[idx+4]) / 5, is_center = 1;
            for (int j = 0; j < 5; j++) if (abs(runs[idx+j] - avg) > avg * 0.5) is_center = 0;
            if (!is_center) continue;
        }
        idx += 5;
        int right_digits = is_ean8 ? 4 : 6;
        for (int i = 0; i < right_digits; i++) {
            int best_d = -1, best_err = 999999;
            for (int d = 0; d < 10; d++) {
                int err = match_code(&runs[idx], r_codes[d]);
                if (err < best_err) { best_err = err; best_d = d; }
            }
            if (best_d == -1 || best_err > 50) break;
            decoded[left_digits + i] = '0' + best_d; idx += 4;
        }

        char final_code[16] = {0};
        if (!is_ean8) {
            int first_d = -1;
            for (int d = 0; d < 10; d++) if (strcmp(ean13_parity[d], parities) == 0) { first_d = d; break; }
            if (first_d == -1) continue;
            final_code[0] = '0' + first_d; strcpy(final_code + 1, decoded);
        } else {
            strcpy(final_code, decoded);
        }

        int len = strlen(final_code);
        if (gs1_check_digit(final_code, len - 1) == (final_code[len-1] - '0')) {
            stbi_image_free(rgb); char* out = (char*)malloc(len + 1); strcpy(out, final_code); return out;
        }
    }
    stbi_image_free(rgb); return NULL;
}

// --- MAIN DEMO ---
int main(int argc, char** argv)
{
    printf("--- Pure C Universal Barcode Tool ---\n\n");

    // ITF
    encode_itf("12345678901234", "test_itf.png", 2);
    char* d1 = decode_itf("test_itf.png");
    printf("ITF-14 decoded: %s\n\n", d1 ? d1 : "FAILED");
    if (d1) free(d1);

    // EAN-13
    encode_ean("590123412345", "test_ean13.png", 2);
    char* d2 = decode_ean("test_ean13.png");
    printf("EAN-13 decoded: %s\n\n", d2 ? d2 : "FAILED");
    if (d2) free(d2);

    // UPC-A
    encode_ean("01234567890", "test_upca.png", 2);
    char* d3 = decode_ean("test_upca.png");
    printf("UPC-A decoded: %s\n\n", d3 ? d3 : "FAILED");
    if (d3) free(d3);

    // EAN-8
    encode_ean("1234567", "test_ean8.png", 2);
    char* d4 = decode_ean("test_ean8.png");
    printf("EAN-8 decoded: %s\n\n", d4 ? d4 : "FAILED");
    if (d4) free(d4);

    // Code 128 text
    encode_code128("Hello-123", "test_code128_text.png", 2);
    char* d5 = decode_code128("test_code128_text.png");
    printf("Code 128 text decoded: %s\n\n", d5 ? d5 : "FAILED");
    if (d5) free(d5);

    // Code 128 numeric -> uses Code C
    encode_code128("123456789012", "test_code128_numeric.png", 2);
    char* d6 = decode_code128("test_code128_numeric.png");
    printf("Code 128 numeric decoded: %s\n\n", d6 ? d6 : "FAILED");
    if (d6) free(d6);

    // Code 39
    encode_code39("CODE 39", "test_code39.png", 2);
    char* d7 = decode_code39("test_code39.png");
    printf("Code 39 decoded: %s\n\n", d7 ? d7 : "FAILED");
    if (d7) free(d7);

    return 0;
}