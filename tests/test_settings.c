// Read UefiSeven.ini files, good and hostile ones, from buffers that end where
// the file ends. The address sanitizer finds every access behind them.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Settings.c"

VOID *EFIAPI ZeroMem(VOID *d, UINTN n) { return memset(d, 0, n); }
INTN EFIAPI CompareMem(CONST VOID *a, CONST VOID *b, UINTN n) { return memcmp(a, b, n); }
UINTN EFIAPI AsciiStrLen(CONST CHAR8 *p) { return strlen(p); }

static SETTINGS settings;
static INVALID_LINES invalid;
static char shown[ARRAY_SIZE(invalid.Text)];

// What the user is told fits on a screen and can be printed, whatever the
// file says.
static void read_file(const void *data, size_t size) {
  CHAR8 *file = malloc(size);
  memcpy(file, data, size);
  memset(&settings, 0xa5, sizeof(settings));
  memset(&invalid, 0xa5, sizeof(invalid));
  ReadSettings(file, size, &settings, &invalid);
  free(file);

  unsigned column = 0, lines = 0, n = 0;
  for (const CHAR16 *p = invalid.Text; *p; p++) {
    assert(p < invalid.Text + ARRAY_SIZE(invalid.Text) - 1);
    if (*p == '\r') {
      assert(*++p == '\n' && column && column <= 78);
      column = 0;
      lines++;
    } else {
      assert(*p >= ' ' && *p <= '~');
      column++;
    }
    shown[n++] = (char)*p;
  }
  shown[n] = 0;
  assert(!column && lines == 2 * MIN(invalid.Count, 5) + (invalid.Count > 5));
  assert(settings.ReplaceExistingHandler <= 1 && settings.ContinueAbove4g <= 1 && settings.ContinueWithoutVga <= 1);
  assert(settings.ContinueWithoutPageZero <= 1 && settings.AllowBootConfigurationChange <= 1 && settings.Verbose <= 1 && settings.LogFile <= 1);
}
#define READ(text) read_file(text, sizeof(text) - 1)

static BOOLEAN defaults(void) {
  static const SETTINGS none;
  return !memcmp(&settings, &none, sizeof(none));
}

// The line is the only one that is not valid and changes nothing.
static void reject(const char *text, const char *message) {
  read_file(text, strlen(text));
  if (!defaults() || invalid.Count != 1 || strcmp(shown, message)) {
    printf("%s\ngives %u invalid lines:\n%s", text, invalid.Count, shown);
    abort();
  }
}

static void test_values(void) {
  READ("[config]\nreplace_existing_handler=1\nframebuffer_above_4g=continue\n"
       "no_vga_registers=continue\npage_zero_refused=continue\nboot_configuration_change=allow\n"
       "verbose=1\nlogfile=1\n");
  assert(!invalid.Count && settings.ReplaceExistingHandler && settings.ContinueAbove4g && settings.ContinueWithoutVga);
  assert(settings.ContinueWithoutPageZero && settings.AllowBootConfigurationChange && settings.Verbose && settings.LogFile);
  // Each name belongs to its own field.
  READ("[config]\nreplace_existing_handler=1");
  settings.ReplaceExistingHandler ^= 1;
  assert(defaults() && !invalid.Count);
  READ("[config]\nframebuffer_above_4g=continue");
  settings.ContinueAbove4g ^= 1;
  assert(defaults() && !invalid.Count);
  READ("[config]\nno_vga_registers=continue");
  settings.ContinueWithoutVga ^= 1;
  assert(defaults() && !invalid.Count);
  READ("[config]\npage_zero_refused=continue");
  settings.ContinueWithoutPageZero ^= 1; // This allows no change.
  assert(defaults() && !invalid.Count);
  READ("[config]\nboot_configuration_change=allow");
  settings.AllowBootConfigurationChange ^= 1;
  assert(defaults() && !invalid.Count);
  READ("[config]\nverbose=1");
  settings.Verbose ^= 1;
  assert(defaults() && !invalid.Count);
  READ("[config]\nlogfile=1");
  settings.LogFile ^= 1;
  assert(defaults() && !invalid.Count);
}

// What is not a setting but allowed.
static void test_form(void) {
  static const char *const files[] = {
    "", "\n", "\r", "\r\n\r\n", " \t \n\t", "; x", "# [x]\n;verbose=2", "[config]", "\xef\xbb\xbf", "\xef\xbb\xbf; x",
    "[config]\n[config]\n", " [config]\t; the section\n", "[config]\nverbose=0", "[config]\nframebuffer_above_4g=prompt#x"
  };
  for (unsigned i = 0; i < ARRAY_SIZE(files); i++) {
    read_file(files[i], strlen(files[i]));
    assert(defaults() && !invalid.Count && !shown[0]);
  }
  static const char *const on[] = {
    "[config]\nverbose=1\n", "[config]\r\nverbose=1\r\n", "[config]\rverbose=1\r", "[config]\nverbose=1",
    "\xef\xbb\xbf[config]\n\t verbose \t= 1 ;=2", "[config]\n\n\nverbose=1#1\n\n"
  };
  for (unsigned i = 0; i < ARRAY_SIZE(on); i++) {
    read_file(on[i], strlen(on[i]));
    assert(settings.Verbose && !invalid.Count);
  }
}

static void test_messages(void) {
  reject("[config]\nverbose=2", "  Line 2: verbose=2\n    Allowed: 0 or 1. UefiSeven uses 0.\n");
  reject("[config]\nverbose=", "  Line 2: verbose=\n    Allowed: 0 or 1. UefiSeven uses 0.\n");
  reject("[config]\r\n\r\npage_zero_refused = Continue ; x\r\n",
         "  Line 3: page_zero_refused = Continue\n    Allowed: prompt or continue. UefiSeven uses prompt.\n");
  // Lines are counted as an editor does, whatever ends them.
  reject("\r\r\n\n[config]\r\rlogfile=yes", "  Line 6: logfile=yes\n    Allowed: 0 or 1. UefiSeven uses 0.\n");
  reject("[config]\nforce_fakevesa=0",
         "  Line 2: force_fakevesa=0\n    This setting is now called replace_existing_handler.\n");
  reject("[config]\nVerbose=1", "  Line 2: Verbose=1\n    There is no setting with this name.\n");
  reject("[config]\nverbos=1", "  Line 2: verbos=1\n    There is no setting with this name.\n");
  reject("[config]\nresolution=1920x1080", "  Line 2: resolution=1920x1080\n    There is no setting with this name.\n");
  reject("[config]\n=1", "  Line 2: =1\n    There is no setting with this name.\n");
  reject("[config]\nverbose", "  Line 2: verbose\n    A setting has the form name=value.\n");
  reject("verbose=1", "  Line 1: verbose=1\n    This line is not in the section [config].\n");
  reject("\xef\xbb\xbfx", "  Line 1: x\n    This line is not in the section [config].\n");
  reject("[config", "  Line 1: [config\n    The only section is [config].\n");
  reject("[config]\n[Config] # x", "  Line 2: [Config]\n    The only section is [config].\n");
  // A wrong section does not take its lines along unnoticed.
  READ("[config]\n[video]\nverbose=1");
  assert(defaults() && invalid.Count == 2);
  // The second of two lines would otherwise win or lose silently.
  READ("[config]\nverbose=1\nverbose=0");
  assert(settings.Verbose && invalid.Count == 1);
  assert(!strcmp(shown, "  Line 3: verbose=0\n    This setting is already set above. The first line counts.\n"));
  READ("[config]\nverbose=x\nverbose=1");
  assert(defaults() && invalid.Count == 2);

  // Only the first lines are shown and all are counted.
  READ("[config]\na\nb\nc\nd\ne\n");
  assert(invalid.Count == 5 && strstr(shown, "Line 6: e\n") && !strstr(shown, "more"));
  READ("[config]\na\nb\nc\nd\ne\nf\ng\nverbose=1");
  assert(invalid.Count == 7 && strstr(shown, "Line 6: e\n") && !strstr(shown, "Line 7"));
  assert(strstr(shown, "form name=value.\n  ... and 2 more\n") && settings.Verbose);
}

static void test_hostile(void) {
  // A NUL is no terminator, and nothing in the file formats anything.
  READ("[config]\nverbose=1\0\nlogfile=1");
  assert(!settings.Verbose && settings.LogFile && strstr(shown, "  Line 2: verbose=1?\n"));
  READ("[config]\n\x1b[2J%s%n\xc3\xa4\tx");
  assert(invalid.Count == 1 && strstr(shown, "  Line 2: ?[2J%s%n???x\n"));
  // Long lines are cut.
  size_t size = 1 << 20;
  char *big = malloc(size);
  memset(big, 'x', size);
  read_file(big, size);
  char cut[80] = "  Line 1: ";
  memset(cut + 10, 'x', 56);
  assert(invalid.Count == 1 && !strncmp(shown, strcat(cut, "...\n"), 70));
  read_file(big, 56);
  assert(!strstr(shown, "..."));
  // And many lines are counted.
  for (size_t i = 1; i < size; i += 2) big[i] = '\n';
  read_file(big, size);
  assert(invalid.Count == size / 2 && strstr(shown, "  ... and 524283 more\n"));
  memset(big, ';', size);
  read_file(big, size);
  assert(!invalid.Count);
  memset(big, 0, size);
  read_file(big, size);
  assert(invalid.Count == 1);
  free(big);
  // What looks like the start of something may be all there is.
  static const char start[] = "\xef\xbb\xbf[config]\r\npage_zero_refused=continue\r\n";
  for (size_t n = 0; n < sizeof(start); n++) {
    for (size_t from = 0; from <= n; from++) read_file(start + from, n - from);
  }

  // Pieces of settings files in any order.
  static const char *const pieces[] = {
    "[config]", "[", "]", "\n", "\r", "\r\n", "=", ";", "#", " ", "\t", "\xef\xbb\xbf", "\xff", "\0", "%s", "x", "0", "1",
    "65535", "99999999999999999999", "verbose", "logfile", "framebuffer_above_4g", "continue",
    "prompt", "page_zero_refused", "no_vga_registers", "replace_existing_handler", "force_fakevesa", "[config]\nverbose=1\n"
  };
  unsigned random = 1;
  for (int i = 0; i < 100000; i++) {
    char file[2048];
    size_t n = 0;
    for (unsigned k = 0; k < 40; k++) {
      random = random * 1103515245 + 12345;
      const char *piece = pieces[(random >> 16) % ARRAY_SIZE(pieces)];
      size_t length = *piece ? strlen(piece) : 1;
      memcpy(file + n, piece, length);
      n += length;
    }
    read_file(file, n);
  }
}

// The file that is delivered sets every setting to its default.
static void test_delivered(void) {
  char file[8192], line[100];
  FILE *f = fopen("UefiSeven.ini", "rb");
  assert(f);
  size_t size = fread(file, 1, sizeof(file) - 1, f);
  file[size] = 0;
  assert(feof(f) && !fclose(f));
  read_file(file, size);
  assert(defaults() && !invalid.Count);
  for (unsigned i = 0; i < ARRAY_SIZE(mSettings); i++) {
    snprintf(line, sizeof(line), "\n%s=%s\n", mSettings[i].Name, mSettings[i].Default);
    assert(strstr(file, line));
  }
}

int main(void) {
  test_values();
  test_form();
  test_messages();
  test_hostile();
  test_delivered();
  puts("Passed settings: values, form, messages, hostile files and the delivered file.");
  return 0;
}
