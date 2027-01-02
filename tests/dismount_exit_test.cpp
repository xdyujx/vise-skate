#include "dismount_exit.hpp"
#include <cassert>
#include <initializer_list>

using Action = DismountExit::Action;

int main() {
    SvLifecycleState life{};
    DismountExit exit;
    life.phase = SV_LIFECYCLE_RELEASED;
    life.skate_state = 500;
    life.board_possession = 1;
    assert(!exit.begin(life, 0));
    life.phase = SV_LIFECYCLE_RIDING;
    life.board_possession = 0;
    for (unsigned state : {100u, 200u, 401u}) {
        life.skate_state = state;
        assert(exit.begin(life, 10));
        assert(exit.advance(life, 10) == Action::neutral);
        if (state != 100) assert(exit.advance(life, 126) == Action::neutral);
        life.skate_state = 100;
        assert(exit.advance(life, 150) == Action::press);
        life.phase = SV_LIFECYCLE_DISMOUNTING;
        life.skate_state = 103;
        assert(exit.advance(life, 190) == Action::neutral);
        life.skate_state = 500;
        life.board_possession = 1;
        assert(exit.advance(life, 850) == Action::neutral);
        life.phase = SV_LIFECYCLE_RELEASED;
        assert(exit.advance(life, 1100) == Action::finished);
        life.phase = SV_LIFECYCLE_RIDING;
        life.board_possession = 0;
    }
    life.skate_state = 100;
    assert(exit.begin(life, 0));
    assert(exit.advance(life, 20) == Action::press);
    assert(exit.advance(life, 200) == Action::neutral);
    assert(exit.advance(life, 690) == Action::press);
    assert(exit.advance(life, 1500) == Action::neutral);
    assert(exit.advance(life, 3500) == Action::fallback);
    life.phase = SV_LIFECYCLE_DISMOUNTING;
    life.skate_state = 103;
    assert(exit.begin(life, 0));
    assert(exit.advance(life, 800) == Action::neutral);
    life.skate_state = 300;
    assert(exit.advance(life, 810) == Action::fallback);
}
