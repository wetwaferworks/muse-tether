/* Phase 4 coordinator regression test: every tool-list fragment
 * the server splices into tools/list must parse as a JSON array
 * of named tool objects. Guards the F-01 defect found at
 * integration (a missing '{' in the input fragment's
 * mouse_scroll object, which no name-grepping smoke could see).
 *
 * Bench tooling; not part of the product.
 */
#include <stdio.h>
#include <string.h>

#include "../server/json.h"
#include "../server/tools.h"
#include "../server/transfer.h"
#include "../server/input.h"
#include "../server/browser.h"
#include "../server/telemetry.h"

static int failures = 0;
static int checks = 0;

static void check_fragment(const char *label, const char *json,
                           int want_count) {
    char err[128];
    Json *root = json_parse(json, err, sizeof err);
    checks++;
    if (!root) {
        printf("FAIL: %s does not parse: %s\n", label, err);
        failures++;
        return;
    }
    checks++;
    if (root->type != JSON_ARRAY) {
        printf("FAIL: %s is not a JSON array\n", label);
        failures++;
        json_free(root);
        return;
    }
    int n = (int)root->count;
    checks++;
    if (n != want_count) {
        printf("FAIL: %s has %d tools, want %d\n", label, n, want_count);
        failures++;
    }
    for (int i = 0; i < n; i++) {
        const Json *tool = root->items[i];
        const char *name = tool ? json_get_string(tool, "name", NULL)
                                : NULL;
        checks++;
        if (!name || !*name) {
            printf("FAIL: %s tool %d has no name\n", label, i);
            failures++;
        }
    }
    printf("PASS: %s parses (%d tools)\n", label, n);
    json_free(root);
}

int main(void) {
    check_fragment("TETHER_TOOLS_JSON", TETHER_TOOLS_JSON, 15);
    check_fragment("TETHER_TRANSFER_TOOLS_JSON",
                   TETHER_TRANSFER_TOOLS_JSON, 5);
    check_fragment("TETHER_INPUT_TOOLS_JSON",
                   TETHER_INPUT_TOOLS_JSON, 6);
    check_fragment("TETHER_BROWSER_TOOLS_JSON",
                   TETHER_BROWSER_TOOLS_JSON, 5);
    check_fragment("TETHER_TELEMETRY_TOOLS_JSON",
                   TETHER_TELEMETRY_TOOLS_JSON, 5);
    printf("test_tools_json: %d checks, %d failures\n", checks,
           failures);
    return failures ? 1 : 0;
}
