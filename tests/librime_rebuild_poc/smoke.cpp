#include <rime_api.h>
#include <cstdio>
#include <cstring>
#include <string>

int main(int argc, char **argv) {
  if (argc != 3) return 1;
  auto* api = rime_get_api();
  if (!api || !RIME_API_AVAILABLE(api, select_candidate_on_current_page)) return 2;
  RIME_STRUCT(RimeTraits, traits);
  traits.shared_data_dir = argv[1];
  traits.user_data_dir = argv[2];
  traits.distribution_name = "Hagemi experimental build";
  traits.distribution_code_name = "hagemi_rebuild_poc";
  traits.distribution_version = "0";
  traits.app_name = "rime.hagemi_rebuild_poc";
  api->setup(&traits);
  api->initialize(&traits);
  auto finish = [&](int code) { api->finalize(); return code; };
  if (!api->start_maintenance(True)) return finish(3);
  api->join_maintenance_thread();
  auto session = api->create_session();
  if (!session) return finish(4);
  if (!api->select_schema(session, "luna_pinyin")) return finish(5);
  if (!api->process_key(session, 'n', 0) || !api->process_key(session, 'i', 0)) return finish(6);
  RIME_STRUCT(RimeContext, context);
  if (!api->get_context(session, &context)) return finish(7);
  int index = -1;
  const char* expected = "\xe4\xbd\xa0";
  for (int i = 0; i < context.menu.num_candidates; ++i) {
    if (context.menu.candidates[i].text && std::strcmp(context.menu.candidates[i].text, expected) == 0) {
      index = i;
      break;
    }
  }
  api->free_context(&context);
  if (index < 0 || !api->select_candidate_on_current_page(session, index)) return finish(8);
  RIME_STRUCT(RimeCommit, commit);
  if (!api->get_commit(session, &commit)) return finish(9);
  bool valid = commit.text && std::strcmp(commit.text, expected) == 0;
  api->free_commit(&commit);
  api->destroy_session(session);
  if (!valid) return finish(10);
  std::puts("Pinned source ABI smoke: ni -> expected UTF-8 commit PASS");
  return finish(0);
}
