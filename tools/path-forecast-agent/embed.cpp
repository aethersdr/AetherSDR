// The page and the trained weights, built into the program. build.py gives the
// file names; without WEIGHTS_FILE this build has no forecast.
#include <cstddef>

extern const char kPage[] = {
#embed PAGE_FILE
};
extern const std::size_t kPageSize = sizeof kPage;

#ifdef WEIGHTS_FILE
extern const unsigned char kWeights[] = {
#embed WEIGHTS_FILE
};
extern const std::size_t kWeightsSize = sizeof kWeights;
extern const char kWeightsId[] = WEIGHTS_ID;
#else
extern const unsigned char kWeights[] = {0};
extern const std::size_t kWeightsSize = 0;
extern const char kWeightsId[] = "";
#endif
