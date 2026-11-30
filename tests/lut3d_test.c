/* Unit test for Common/pgen-lut3d.h.
 *
 *   cc -O2 -std=gnu11 -o lut3d_test tests/lut3d_test.c -lm && ./lut3d_test
 *
 * Builds .cube and madVR .3dlut files in memory, laid out exactly as
 * ArgyllCMS collink and PGenerator+ write them, and checks that the
 * Companion reads both formats as the same transform.
 */
#include "../Common/pgen-lut3d.h"

#include <stdarg.h>

static int failures = 0;

static void check(bool ok, const char *format, ...)
{
    if (!ok) {
        va_list args;
        va_start(args, format);
        fprintf(stderr, "FAIL: ");
        vfprintf(stderr, format, args);
        fprintf(stderr, "\n");
        va_end(args);
        failures++;
    }
}

static void close_to(double actual, double expected, double tolerance, const char *what)
{
    check(fabs(actual - expected) <= tolerance, "%s: %.7f != %.7f (tol %.2g)", what, actual, expected, tolerance);
}

/* A smooth, clearly non-identity transform with channel crosstalk. */
static void test_transform(const double in[3], double out[3])
{
    out[0] = 0.92 * pow(in[0], 1.08) + 0.05 * in[1];
    out[1] = 0.03 * in[0] + 0.95 * in[1] + 0.02 * in[2];
    out[2] = 0.04 * in[1] + 0.90 * pow(in[2], 0.95) + 0.03;
}

static char *make_cube(int size, double domain_lo, double domain_hi, size_t *length)
{
    size_t capacity = (size_t)size * size * size * 40 + 256, used = 0;
    char *text = malloc(capacity);
    used += sprintf(text + used, "# test cube\r\nTITLE \"unit test\"\r\nLUT_3D_SIZE %d\r\n", size);
    if (domain_lo != 0.0 || domain_hi != 1.0)
        used += sprintf(text + used, "DOMAIN_MIN %g %g %g\nDOMAIN_MAX %g %g %g\n",
                        domain_lo, domain_lo, domain_lo, domain_hi, domain_hi, domain_hi);
    for (int b = 0; b < size; b++)
        for (int g = 0; g < size; g++)
            for (int r = 0; r < size; r++) {
                double in[3] = { r / (double)(size - 1), g / (double)(size - 1), b / (double)(size - 1) }, out[3];
                test_transform(in, out);
                used += sprintf(text + used, "%.6f %.6f %.6f\n", out[0], out[1], out[2]);
            }
    *length = used;
    return text;
}

static void put32(unsigned char *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put16(unsigned char *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

/* madVR .3dlut as collink writes it: header to 0x4000, B fastest, B,G,R
 * uint16 per node, TV (code << 8) or full (v * 65535) output. */
static unsigned char *make_madvr(int bits, bool tv_in, bool tv_out, bool with_cal, const char *extra_params,
                                 size_t *length)
{
    int n = 1 << bits;
    size_t nodes = (size_t)n * n * n, lut_bytes = nodes * 6, offset = 0x4000;
    size_t total = offset + lut_bytes + (with_cal ? 16 + 3 * 256 * 2 : 0);
    unsigned char *data = calloc(1, total);
    char params[512];
    int param_length;
    memcpy(data, "3DLT", 4);
    put32(data + 4, 1);
    strcpy((char *)data + 8, "unit test");
    for (int c = 0; c < 3; c++) put32(data + 48 + 4 * c, (uint32_t)bits);
    put32(data + 64, 16);
    param_length = sprintf(params, "%sInput_Range %s\r\nOutput_Range %s\r\n", extra_params ? extra_params : "",
                           tv_in ? "16 235" : "0 255", tv_out ? "16 235" : "0 255");
    put32(data + 72, 0x200);
    put32(data + 76, (uint32_t)param_length + 1);
    memcpy(data + 0x200, params, (size_t)param_length);
    put32(data + 80, (uint32_t)offset);
    put32(data + 88, (uint32_t)lut_bytes);
    put32(data + 92, (uint32_t)lut_bytes);
    {
        unsigned char *p = data + offset;
        for (int r = 0; r < n; r++)
            for (int g = 0; g < n; g++)
                for (int b = 0; b < n; b++) {
                    int idx[3] = { r, g, b };
                    double in[3], out[3];
                    for (int c = 0; c < 3; c++) {
                        double code = idx[c] * 255.0 / (n - 1);
                        in[c] = tv_in ? (code - 16.0) / 219.0 : code / 255.0;
                        if (in[c] < 0.0) in[c] = 0.0;
                        if (in[c] > 1.0) in[c] = 1.0;
                    }
                    test_transform(in, out);
                    for (int c = 2; c >= 0; c--) {
                        double v = out[c];
                        int iv = tv_out ? (int)((16.0 + 219.0 * v) / 255.0 * 0xff00 + 0.5)
                                        : (int)(v * 0xffff + 0.5);
                        if (iv < 0) iv = 0;
                        if (iv > 0xffff) iv = 0xffff;
                        put16(p, (uint16_t)iv);
                        p += 2;
                    }
                }
    }
    if (with_cal) {
        unsigned char *p = data + offset + lut_bytes;
        memcpy(p, "cal1", 4);
        put32(p + 4, 1); put32(p + 8, 256); put32(p + 12, 2);
        for (int c = 0; c < 3; c++)
            for (int i = 0; i < 256; i++)
                put16(p + 16 + (c * 256 + i) * 2, (uint16_t)(pow(i / 255.0, c == 0 ? 1.1 : 1.0) * 65535.0 + 0.5));
    }
    *length = total;
    return data;
}

static void test_identity_cube(void)
{
    const char *text = "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
    PgenLut3d lut;
    char error[160] = "";
    double rgb[3] = { 0.25, 0.5, 0.75 };
    check(pgen_lut3d_parse((const unsigned char *)text, strlen(text), &lut, error, sizeof(error)),
          "identity cube parse: %s", error);
    pgen_lut3d_apply_patch(&lut, rgb, 0.0, 1.0);
    close_to(rgb[0], 0.25, 1e-9, "identity r");
    close_to(rgb[1], 0.5, 1e-9, "identity g");
    close_to(rgb[2], 0.75, 1e-9, "identity b");
    pgen_lut3d_free(&lut);
}

static void test_cube_red_fastest(void)
{
    /* Only the r=1,g=0,b=0 node is non-identity: proves red is fastest. */
    const char *text = "LUT_3D_SIZE 2\n0 0 0\n0.5 0.1 0.2\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
    PgenLut3d lut;
    char error[160] = "";
    double in[3] = { 1, 0, 0 }, out[3];
    check(pgen_lut3d_parse((const unsigned char *)text, strlen(text), &lut, error, sizeof(error)),
          "order cube parse: %s", error);
    pgen_lut3d_apply_signal(&lut, in, out);
    close_to(out[0], 0.5, 1e-6, "red node r");
    close_to(out[1], 0.1, 1e-6, "red node g");
    close_to(out[2], 0.2, 1e-6, "red node b");
    pgen_lut3d_free(&lut);
}

static void test_cube_rejects(void)
{
    const char *bad[] = {
        "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n",
        "LUT_1D_SIZE 4\n0 0 0\n",
        "0 0 0\nLUT_3D_SIZE 2\n",
        "LUT_3D_SIZE 2\n0 0 x\n",
        "",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        PgenLut3d lut;
        char error[160] = "";
        bool ok = pgen_lut3d_parse((const unsigned char *)bad[i], strlen(bad[i]), &lut, error, sizeof(error));
        check(!ok && error[0], "bad cube %zu accepted", i);
        check(!lut.cube && !lut.madvr, "bad cube %zu leaked", i);
    }
}

/* madVR and .cube from the same transform must agree on node codes. */
static void test_madvr_matches_cube(bool tv_in, bool tv_out)
{
    size_t cube_length, madvr_length;
    char *cube_text = make_cube(65, 0.0, 1.0, &cube_length);
    unsigned char *madvr_data = make_madvr(8, tv_in, tv_out, false, NULL, &madvr_length);
    PgenLut3d cube, madvr;
    char error[160] = "";
    check(pgen_lut3d_parse((unsigned char *)cube_text, cube_length, &cube, error, sizeof(error)), "cube: %s", error);
    check(pgen_lut3d_parse(madvr_data, madvr_length, &madvr, error, sizeof(error)), "madvr: %s", error);
    check(madvr.format == PGEN_LUT3D_MADVR && madvr.size == 256, "madvr format/size");
    /* Full-range 8-bit patches at every 17th code on each axis. */
    for (int r = 0; r <= 255; r += 17)
        for (int g = 0; g <= 255; g += 17)
            for (int b = 0; b <= 255; b += 51) {
                double a[3] = { r / 255.0, g / 255.0, b / 255.0 };
                double m[3] = { a[0], a[1], a[2] };
                double expected[3];
                test_transform(a, expected);
                pgen_lut3d_apply_patch(&madvr, m, 0.0, 1.0);
                for (int c = 0; c < 3; c++) {
                    double e = expected[c] < 0 ? 0 : (expected[c] > 1 ? 1 : expected[c]);
                    char what[96];
                    snprintf(what, sizeof(what), "madvr tv_in=%d tv_out=%d (%d,%d,%d) ch%d", tv_in, tv_out, r, g, b, c);
                    /* TV-range input nodes sit on video codes, so a full-range
                     * patch lands between nodes; allow interpolation error. */
                    close_to(m[c], e, tv_in ? 2.5e-3 : 2e-5, what);
                }
            }
    /* Limited-range patch: code 16..235 carries black..white. */
    {
        double lo = 16.0 / 255.0, hi = 235.0 / 255.0;
        double p[3] = { (16 + 219 * 0.5) / 255.0, (16 + 219 * 0.25) / 255.0, hi };
        double s[3] = { 0.5, 0.25, 1.0 }, expected[3];
        test_transform(s, expected);
        pgen_lut3d_apply_patch(&cube, p, lo, hi);
        for (int c = 0; c < 3; c++) close_to(p[c], lo + expected[c] * (hi - lo), 2e-4, "limited-range cube");
    }
    free(cube_text);
    free(madvr_data);
    pgen_lut3d_free(&cube);
    pgen_lut3d_free(&madvr);
}

static void test_madvr_cal_and_params(void)
{
    size_t length;
    unsigned char *data = make_madvr(4, false, false, true, "Input_Transfer_Function PQ\r\nOutput_Transfer_Function PQ\r\n", &length);
    PgenLut3d lut;
    char error[160] = "";
    double rgb[3] = { 1.0, 1.0, 1.0 }, s[3] = { 1, 1, 1 }, expected[3];
    check(pgen_lut3d_parse(data, length, &lut, error, sizeof(error)), "cal parse: %s", error);
    check(lut.pq, "PQ transfer not detected");
    check(lut.has_cal, "cal1 not detected");
    test_transform(s, expected);
    pgen_lut3d_apply_patch(&lut, rgb, 0.0, 1.0);
    close_to(rgb[0], pow(fmin(expected[0], 1.0), 1.1), 2e-3, "cal1 red ramp");
    close_to(rgb[1], fmin(expected[1], 1.0), 2e-3, "cal1 green ramp");
    pgen_lut3d_free(&lut);
    /* Truncation and compression are refused. */
    check(!pgen_lut3d_parse(data, 0x4000 + 100, &lut, error, sizeof(error)), "truncated madVR accepted");
    put32(data + 84, 1);
    check(!pgen_lut3d_parse(data, length, &lut, error, sizeof(error)), "compressed madVR accepted");
    free(data);
}

static void test_domain(void)
{
    size_t length;
    char *text = make_cube(17, -0.5, 1.5, &length);
    PgenLut3d lut;
    char error[160] = "";
    double in[3] = { 0.5, 0.5, 0.5 }, out[3], lattice[3], expected[3];
    check(pgen_lut3d_parse((unsigned char *)text, length, &lut, error, sizeof(error)), "domain parse: %s", error);
    pgen_lut3d_apply_signal(&lut, in, out);
    /* Signal 0.5 sits at lattice 0.5 of the -0.5..1.5 domain. */
    lattice[0] = lattice[1] = lattice[2] = 0.5;
    test_transform(lattice, expected);
    for (int c = 0; c < 3; c++) close_to(out[c], expected[c], 2e-3, "domain mapping");
    pgen_lut3d_free(&lut);
    free(text);
}

int main(void)
{
    test_identity_cube();
    test_cube_red_fastest();
    test_cube_rejects();
    test_madvr_matches_cube(false, false);
    test_madvr_matches_cube(true, true);
    test_madvr_matches_cube(false, true);
    test_madvr_cal_and_params();
    test_domain();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("pgen-lut3d: all tests passed\n");
    return 0;
}
