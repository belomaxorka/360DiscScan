#include "report_path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static const char session[] = "game:/Reports/R6D5E4F08000";

static void check_launch_paths(void)
{
    static const struct {
        const char *image;
        const char *expected;
    } cases[] = {
        {"\\Device\\Harddisk0\\Partition1\\Apps\\DiscScan\\Gallery\\default.xex",
         "Hdd1:\\Apps\\DiscScan\\Gallery\\Reports\\R6D5E4F08000"},
        {"/device/harddisk0/PARTITION1/default.XEX", "Hdd1:\\Reports\\R6D5E4F08000"},
        {"\\Device\\Mass0\\Disc Scan\\default.xex", "Usb0:\\Disc Scan\\Reports\\R6D5E4F08000"},
        {"\\Device\\Mass1\\Apps\\default.xex", "\\Device\\Mass1\\Apps\\Reports\\R6D5E4F08000"},
        {"\\Device\\Harddisk0\\Partition10\\Apps\\default.xex",
         "\\Device\\Harddisk0\\Partition10\\Apps\\Reports\\R6D5E4F08000"},
        {"Usb3:/Apps/Scan/custom.xex", "Usb3:\\Apps\\Scan\\Reports\\R6D5E4F08000"},
        {"\\??\\hDd1:\\Scan\\default.xex", "hDd1:\\Scan\\Reports\\R6D5E4F08000"},
        {"\\DosDevices\\Usb1:\\default.xex", "Usb1:\\Reports\\R6D5E4F08000"},
        {"GaMe:\\Scan\\default.xex", "Reports\\R6D5E4F08000"},
        {"Hdd1:Scan\\default.xex", "Reports\\R6D5E4F08000"},
        {"Hdd1:\\Apps\\..\\default.xex", "Reports\\R6D5E4F08000"},
        {"Hdd1:\\Apps\\default.xex\\", "Reports\\R6D5E4F08000"},
        {"Hdd1:\\Apps\\report.txt", "Reports\\R6D5E4F08000"},
        {"\\Device\\", "Reports\\R6D5E4F08000"},
        {"default.xex", "Reports\\R6D5E4F08000"},
        {"", "Reports\\R6D5E4F08000"},
        {NULL, "Reports\\R6D5E4F08000"},
    };

    char actual[256];
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        CHECK(ds_report_display_path(actual, sizeof actual, cases[i].image, session));
        CHECK(strcmp(actual, cases[i].expected) == 0);
    }
}

static void check_report_suffix(void)
{
    static const char *const invalid[] = {
        NULL, "", "Hdd1:\\Other\\Reports", "game:Reports", "game:/ReportsForAnotherApp",
        "game:/Reports/../test", "game:/Reports/./test", "game:/Reports//test", "game:/Reports/test/",
        "game:/Reports/test\nline", "game:/Reports/corrupt:name",
    };
    char actual[96];
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        CHECK(!ds_report_display_path(actual, sizeof actual, "Hdd1:\\DiscScan\\default.xex", invalid[i]));
        CHECK(actual[0] == '\0');
    }
    CHECK(ds_report_display_path(actual, sizeof actual, NULL, "game:/Reports"));
    CHECK(strcmp(actual, "Reports") == 0);
    CHECK(ds_report_display_path(actual, sizeof actual, "Hdd1:\\DiscScan\\default.xex",
                                 "Reports/R6D5E4F08000/summary.json"));
    CHECK(strcmp(actual, "Hdd1:\\DiscScan\\Reports\\R6D5E4F08000\\summary.json") == 0);
}

static void check_truncation(void)
{
    static const char expected[] = "Hdd1:\\Apps\\DiscScan\\Reports\\R6D5E4F08000";
    const char *const image = "Hdd1:\\Apps\\DiscScan\\default.xex";
    char actual[sizeof expected + 1];

    memset(actual, '#', sizeof actual);
    CHECK(ds_report_display_path(actual, sizeof expected, image, session));
    CHECK(strcmp(actual, expected) == 0);
    CHECK(actual[sizeof expected] == '#');
    CHECK(!ds_report_display_path(actual, sizeof expected - 1, image, session));
    CHECK(strcmp(actual, "Reports\\R6D5E4F08000") == 0);

    char long_image[1024] = "Hdd1:";
    size_t written = strlen(long_image);
    static const char folder[] = "\\Nested folder";
    for (unsigned i = 0; i < 50; ++i) {
        memcpy(long_image + written, folder, sizeof folder - 1);
        written += sizeof folder - 1;
    }
    strcpy(long_image + written, "\\default.xex");
    CHECK(!ds_report_display_path(actual, sizeof actual, long_image, session));
    CHECK(strcmp(actual, "Reports\\R6D5E4F08000") == 0);
    CHECK(!ds_report_display_path(actual, 6, image, session));
    CHECK(strcmp(actual, "08000") == 0);
    CHECK(!ds_report_display_path(actual, 1, image, session));
    CHECK(actual[0] == '\0');
    CHECK(!ds_report_display_path(actual, 2, NULL, "game:/Reports/\xC3\xA9"));
    CHECK(actual[0] == '\0');
    CHECK(!ds_report_display_path(actual, 0, image, session));
    CHECK(!ds_report_display_path(NULL, sizeof actual, image, session));
}

int main(void)
{
    check_launch_paths();
    check_report_suffix();
    check_truncation();
    return 0;
}
