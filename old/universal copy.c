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
int main(int argc, char** argv) {
    printf("--- Pure C Universal Barcode Tool ---\n");
    
    encode_itf("12345678901234", "test_itf.png", 2);
    char* d1 = decode_itf("test_itf.png");
    printf("ITF-14 Decoded: %s\n\n", d1 ? d1 : "Failed"); if(d1) free(d1);

    encode_ean("590123412345", "test_ean13.png", 2);
    char* d2 = decode_ean("test_ean13.png");
    printf("EAN-13 Decoded: %s\n\n", d2 ? d2 : "Failed"); if(d2) free(d2);

    encode_ean("01234567890", "test_upca.png", 2);
    char* d3 = decode_ean("test_upca.png");
    printf("UPC-A Decoded: %s\n\n", d3 ? d3 : "Failed"); if(d3) free(d3);
    
    encode_ean("1234567", "test_ean8.png", 2);
    char* d4 = decode_ean("test_ean8.png");
    printf("EAN-8 Decoded: %s\n\n", d4 ? d4 : "Failed"); if(d4) free(d4);

    return 0;
}