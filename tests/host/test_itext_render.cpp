#include "panel_fixture.h"

using namespace esphome;
using namespace esphome::nspanel_lovelace;

int main() {
  // Renderer contract: a grid item created with a display name carries that
  // name in its wire (the codegen fallback supplies "Hello" for iText tiles).
  {
    auto entity = std::make_shared<Entity>("iText.Hello");
    GridCardEntityItem item("g1", entity, "Hello");
    const std::string &buf = item.render();
    check(buf == "text~uuid.g1~\xee\x9a\x9d~17299~Hello~",
          "grid item wire is byte-exact");
  }
  // Renderer contract: an entities item with no explicit display name emits
  // the entity value once and does not duplicate the iText text as a name.
  {
    auto entity = std::make_shared<Entity>("iText.Hello");
    EntitiesCardEntityItem item("e1", entity);
    const std::string &buf = item.render();
    check(buf == "text~uuid.e1~\xee\x9a\x9d~17299~~Hello",
          "entities item wire is byte-exact");
  }
  // C++ prefix rule: text is everything after ``iText.``, including a leading
  // dot, so a regression to rfind would drop it.
  {
    Entity e("iText..Hello");
    check(e.get_state() == ".Hello", "iText..Hello state is .Hello");
  }

  printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "all passed", failures,
         failures == 1 ? "" : "s");
  return failures != 0;
}