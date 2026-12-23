#ifndef _ARBITERAI_MODELSTATE_H_
#define _ARBITERAI_MODELSTATE_H_

namespace arbiterAI
{
enum class ModelState {
    Unloaded,
    Downloading,
    Ready,
    Loaded,
    Unloading,
    Loading
};
}
#endif
