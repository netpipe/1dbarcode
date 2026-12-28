/*
 * barcode_itf.c - Single-file pure C Interleaved 2 of 5 (ITF) Barcode Reader/Writer
 *
 * Dependencies: stb_image.h, stb_image_write.h (Public Domain single-header libs)
 * Platforms:    Linux, Mac, Windows (Pure C99, no external dependencies)
 *
 * Compile (GCC/Clang):
 *   gcc barcode_itf.c -o barcode -lm
 * Compile (MSVC):
 *   cl barcode_itf.c /link user32.lib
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

// --- 1. ITF Encoding Table ---
// Generated mathematically using the 2-out-of-5 weights (1, 2, 4, 7, 0). Sum=11 is 0.
// 'W' = Wide (typically 3x narrow width), 'N' = Narrow (1x width)
static const char* itf_patterns[10] = {
    "NNWWN", // 0
    "WNNNW", // 1
    "NWNNW", // 2
    "WWNNN", // 3
    "NNWNW", // 4
    "WNWNN", // 5
    "NWWNN", // 6
    "NNNWW", // 7
    "WNNWN", // 8
    "NWNWN"  // 9
};

// --- 2. Otsu's Binarization (Handles Camera Shadows/Lighting) ---
static int otsu_threshold(const uint8_t* gray, int w, int h) {
    int hist[256] = {0};
    for (int i = 0; i < w * h; i++) hist[gray[i]]++;
    
    int total = w * h;
    float sum = 0;
    for (int i = 0; i < 256; i++) sum += i * hist[i];
    
    float sumB = 0;
    int wB = 0, wF = 0;
    float varMax = 0;
    int threshold = 128;
    
    for (int t = 0; t < 256; t++) {
        wB += hist[t];
        if (wB == 0) continue;
        wF = total - wB;
        if (wF == 0) break;
        
        sumB += (float)(t * hist[t]);
        float mB = sumB / wB;
        float mF = (sum - sumB) / wF;
        
        float varBetween = (float)wB * (float)wF * (mB - mF) * (mB - mF);
        if (varBetween > varMax) {
            varMax = varBetween;
            threshold = t;
        }
    }
    return threshold;
}

// --- 3. ENCODER: String -> Image ---
// Generates an ITF barcode image from a numeric string. Length must be even.
int encode_itf(const char* text, const char* output_filename, int narrow_px) {
    int len = strlen(text);
    if (len % 2 != 0) {
        printf("Error: ITF requires an even number of digits.\n");
        return 0;
    }
    for (int i = 0; i < len; i++) {
        if (!isdigit(text[i])) {
            printf("Error: ITF only supports digits 0-9.\n");
            return 0;
        }
    }

    int wide_px = narrow_px * 3;
    int height = 100; // Fixed height for simplicity
    
    // Calculate total width: Start(4N) + Pairs(10 elements each) + Stop(3 elements) + Quiet Zones
    int modules = 4; // Start: N N N N
    for (int i = 0; i < len; i += 2) {
        modules += 10; // 5 bars + 5 spaces
    }
    modules += 3; // Stop: W N N
    modules += 20; // Quiet zones (10N on each side)

    int total_width_px = 0;
    for (int i = 0; i < 4; i++) total_width_px += narrow_px; // Start
    for (int i = 0; i < len; i += 2) {
        for (int j = 0; j < 5; j++) {
            total_width_px += (itf_patterns[text[i]-'0'][j] == 'W') ? wide_px : narrow_px;
            total_width_px += (itf_patterns[text[i+1]-'0'][j] == 'W') ? wide_px : narrow_px;
        }
    }
    total_width_px += wide_px + narrow_px + narrow_px; // Stop
    total_width_px += 20 * narrow_px; // Quiet zones

    uint8_t* img = (uint8_t*)malloc(total_width_px * height);
    memset(img, 255, total_width_px * height); // White background

    int x = 10 * narrow_px; // Start after quiet zone

    // Draw Start Pattern: N N N N (Bar, Space, Bar, Space)
    for (int i = 0; i < 4; i++) {
        if (i % 2 == 0) { // Bar
            for (int py = 0; py < height; py++)
                for (int px = 0; px < narrow_px; px++)
                    img[py * total_width_px + x + px] = 0;
        }
        x += narrow_px;
    }

    // Draw Data Pairs
    for (int i = 0; i < len; i += 2) {
        const char* bars = itf_patterns[text[i] - '0'];
        const char* spaces = itf_patterns[text[i+1] - '0'];
        
        for (int j = 0; j < 5; j++) {
            int w_bar = (bars[j] == 'W') ? wide_px : narrow_px;
            int w_space = (spaces[j] == 'W') ? wide_px : narrow_px;
            
            // Draw Bar
            for (int py = 0; py < height; py++)
                for (int px = 0; px < w_bar; px++)
                    img[py * total_width_px + x + px] = 0;
            x += w_bar;
            x += w_space; // Skip space (white)
        }
    }

    // Draw Stop Pattern: W N N (Bar, Space, Bar)
    int stop_widths[3] = {wide_px, narrow_px, narrow_px};
    for (int i = 0; i < 3; i++) {
        if (i % 2 == 0) { // Bar
            for (int py = 0; py < height; py++)
                for (int px = 0; px < stop_widths[i]; px++)
                    img[py * total_width_px + x + px] = 0;
        }
        x += stop_widths[i];
    }

    stbi_write_png(output_filename, total_width_px, height, 1, img, total_width_px);
    free(img);
    printf("Successfully encoded %d digits to %s\n", len, output_filename);
    return 1;
}

// --- 4. DECODER: Image -> String ---
// Extracts a horizontal scanline, binarizes it, and decodes the ITF run-lengths.
char* decode_itf(const char* image_filename) {
    int w, h, c;
    uint8_t* rgb = stbi_load(image_filename, &w, &h, &c, 1); // Force grayscale
    if (!rgb) return NULL;

    int thresh = otsu_threshold(rgb, w, h);
    
    // Scan multiple rows in the middle third of the image for robustness
    for (int y = h / 3; y < 2 * (h / 3); y++) {
        int row_start = y * w;
        
        // 1. Convert to run-lengths (widths of consecutive black/white pixels)
        int runs[2048];
        int num_runs = 0;
        int current_color = (rgb[row_start] < thresh) ? 1 : 0; // 1=black, 0=white
        int run_len = 0;

        for (int x = 0; x < w; x++) {
            int color = (rgb[row_start + x] < thresh) ? 1 : 0;
            if (color == current_color) {
                run_len++;
            } else {
                if (num_runs < 2048) runs[num_runs++] = run_len;
                current_color = color;
                run_len = 1;
            }
        }
        if (num_runs < 2048) runs[num_runs++] = run_len;

        // 2. Find the Start Pattern (N N N N)
        // It should be the first 4 runs after the initial quiet zone (white space)
        int start_idx = -1;
        for (int i = 0; i < num_runs - 4; i++) {
            if (i % 2 != 0) continue; // Must start on a Black bar
            // Check if 4 runs are roughly equal and narrow
            int avg = (runs[i] + runs[i+1] + runs[i+2] + runs[i+3]) / 4;
            int is_start = 1;
            for (int j = 0; j < 4; j++) {
                if (abs(runs[i+j] - avg) > avg * 0.5) is_start = 0;
            }
            if (is_start) {
                start_idx = i + 4; // Start decoding after the start pattern
                break;
            }
        }

        if (start_idx == -1 || start_idx >= num_runs - 3) continue; // Try next row

        // 3. Decode Data Pairs (10 runs per pair: 5 bars, 5 spaces)
        char result[256] = {0};
        int res_idx = 0;
        int idx = start_idx;

        while (idx + 10 <= num_runs - 3) { // Ensure we have 10 runs + stop pattern
            int bar_runs[5], space_runs[5];
            for (int j = 0; j < 5; j++) {
                bar_runs[j] = runs[idx + j * 2];
                space_runs[j] = runs[idx + j * 2 + 1];
            }

            // Calculate threshold for Wide vs Narrow for this specific character pair
            // This makes it completely scale and distance invariant!
            int sum_bars = 0, sum_spaces = 0;
            for (int j = 0; j < 5; j++) {
                sum_bars += bar_runs[j];
                sum_spaces += space_runs[j];
            }
            int thresh_bars = sum_bars / 3;   // 2 wide (6x) + 3 narrow (3x) = 9x. Avg = 1.8x. Thresh ~ 1.5x
            int thresh_spaces = sum_spaces / 3;

            // Match bars pattern
            int val1 = -1;
            for (int d = 0; d < 10; d++) {
                int match = 1;
                for (int j = 0; j < 5; j++) {
                    int is_wide = (bar_runs[j] > thresh_bars);
                    int exp_wide = (itf_patterns[d][j] == 'W');
                    if (is_wide != exp_wide) { match = 0; break; }
                }
                if (match) { val1 = d; break; }
            }

            // Match spaces pattern
            int val2 = -1;
            for (int d = 0; d < 10; d++) {
                int match = 1;
                for (int j = 0; j < 5; j++) {
                    int is_wide = (space_runs[j] > thresh_spaces);
                    int exp_wide = (itf_patterns[d][j] == 'W');
                    if (is_wide != exp_wide) { match = 0; break; }
                }
                if (match) { val2 = d; break; }
            }

            if (val1 == -1 || val2 == -1) {
                break; // Decoding error on this row, try next row
            }

            result[res_idx++] = '0' + val1;
            result[res_idx++] = '0' + val2;
            idx += 10;
        }

        stbi_image_free(rgb);
        if (res_idx > 0) {
            char* out = (char*)malloc(res_idx + 1);
            strcpy(out, result);
            return out; // Success!
        }
    }

    stbi_image_free(rgb);
    return NULL; // Failed to decode
}

// --- MAIN DEMO ---
int main(int argc, char** argv) {
    printf("--- Pure C ITF Barcode Tool ---\n");
    
    // 1. ENCODE
    const char* test_data = "12345678901234"; // 14 digits (Standard ITF-14)
    const char* img_file = "test_barcode.png";
    encode_itf(test_data, img_file, 2); // 2px narrow width

    // 2. DECODE
    printf("Attempting to decode %s...\n", img_file);
    char* decoded = decode_itf(img_file);
    if (decoded) {
        printf("Decoded successfully: %s\n", decoded);
        free(decoded);
    } else {
        printf("Failed to decode.\n");
    }

    return 0;
}