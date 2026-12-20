/* Callback-level regression checks, without a compositor. */
#define main helper_main
#include "../native/labwc-helper.c"
#undef main
#include <assert.h>

static void assert_old(struct view *v) {
    assert(!strcmp(getstr(v->committed, "title"), "old"));
    assert(!json_object_get_boolean(json_object_object_get(v->committed, "minimized")));
}

int main(void) {
    wl_list_init(&views); wl_list_init(&outputs);
    struct output a = {.name = strdup("A")}, b = {.name = strdup("B")};
    /* Distinct identity only; these proxies are never dereferenced. */
    a.proxy = (struct wl_output *)&a; b.proxy = (struct wl_output *)&b;
    wl_list_insert(&outputs, &a.link); wl_list_insert(&outputs, &b.link);
    struct view p = {0}, v = {0};
    strcpy(p.id, "parent"); strcpy(v.id, "child");
    v.parent = &p; v.title = strdup("old");
    wl_list_insert(&views, &v.link);
    enter(&v, NULL, a.proxy); done(&v, NULL);
    title(&v, NULL, "pending");
    enter(&v, NULL, b.proxy);
    output_name(&b, NULL, "B-renamed");
    assert_old(&v);
    struct json_object *members = json_object_object_get(v.committed, "output-names");
    assert(json_object_array_length(members) == 1); /* pending enter is not published */
    output_name(&a, NULL, "A-renamed");
    assert_old(&v);
    assert(!strcmp(getstr(v.committed, "output-name"), "A-renamed"));
    forget_output(&v, &a);
    assert_old(&v);
    assert(json_object_array_length(json_object_object_get(v.committed, "output-names")) == 0);
    assert(!json_object_object_get(v.committed, "output-name"));
    forget_parent(&v, &p);
    assert_old(&v);
    assert(json_object_get_int(json_object_object_get(v.committed, "parent")) == -1);
    uint32_t minimized = ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED;
    struct wl_array states = {.size = sizeof(minimized), .data = &minimized};
    state(&v, NULL, &states);
    assert_old(&v);
    done(&v, NULL);
    assert(!strcmp(getstr(v.committed, "title"), "pending"));
    assert(json_object_get_boolean(json_object_object_get(v.committed, "minimized")));
    assert(!strcmp(getstr(v.committed, "output-name"), "B-renamed"));

    /* Committed parent must clear even if a different parent is pending. */
    struct view other = {0}; strcpy(other.id, "other");
    v.parent = &p; commit(&v); v.parent = &other;
    forget_parent(&v, &p);
    assert(v.parent == &other);
    assert(json_object_get_int(json_object_object_get(v.committed, "parent")) == -1);
    commit(&v); assert(!strcmp(getstr(v.committed, "parent"), "other"));

    /* Negotiation is independent of toplevel batches; only matching tokens ack. */
    overview_capabilities(NULL, NULL, INTIDE_OVERVIEW_MANAGER_V1_CAPABILITY_OVERVIEW |
        INTIDE_OVERVIEW_MANAGER_V1_CAPABILITY_ENABLED);
    assert(overview_flags == 3);
    overview_reply = json_object_new_object();
    json_object_object_add(overview_reply, "seq", json_object_new_int(901));
    overview_token = 42;
    overview_result(NULL, NULL, 41, INTIDE_OVERVIEW_MANAGER_V1_STATUS_SUCCESS);
    assert(overview_reply != NULL);
    overview_result(NULL, NULL, 42, INTIDE_OVERVIEW_MANAGER_V1_STATUS_INHIBITED);
    assert(overview_reply == NULL);
    overview_reply = json_object_new_object();
    json_object_object_add(overview_reply, "seq", json_object_new_int(902));
    overview_result(NULL, NULL, 42, INTIDE_OVERVIEW_MANAGER_V1_STATUS_SUCCESS);
    assert(overview_reply == NULL);
    overview_capabilities(NULL, NULL, 0);
    assert(overview_flags == 0);
    char unavailable[] = "{\"seq\":903,\"method\":\"intide/overview-toggle\"}";
    request(unavailable);
    /* No fake proxy is dereferenced on the invalid-output path. */
    overview = (struct intide_overview_manager_v1 *)&a;
    overview_flags = 3;
    char unknown[] = "{\"seq\":904,\"method\":\"intide/overview-toggle\",\"data\":{\"output-name\":\"missing\"}}";
    request(unknown);
    overview = NULL;
    overview_flags = 0;

    char frames[] = "bad\0frame\n{\"seq\":77,\"method\":\"window-rules/list-views\"}\npartial";
    size_t remaining = consume_frames(frames, sizeof(frames) - 1);
    assert(remaining == strlen("partial"));
    assert(!memcmp(frames, "partial", remaining));
    json_object_put(v.committed); free(v.title); free(v.outputs); free(v.committed_outputs);
    free(a.name); free(b.name);
    return 0;
}
