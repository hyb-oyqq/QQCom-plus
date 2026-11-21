#include "uimode.h"

#include "persistence/preferencesstore.h"

#include <QString>

namespace UiMode {

bool initialExpertMode(PreferencesStore *store)
{
    const QString key = QString::fromLatin1(ExpertModeKey);
    if (store->contains(key)) return store->value(key).toBool();
    const bool expert = !store->isEmpty();
    store->setValue(key, expert);
    return expert;
}

}
