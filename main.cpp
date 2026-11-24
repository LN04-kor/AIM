#include <cstdio>
#include <vector>
#include <numeric>

int main()
{
    std::vector<float> weights = {1.0, 2.0, 3.0};
    std::vector<float> inputs = {0.5, -0.2, 0.8};
    std::vector<float> merged;

    merged.reserve(weights.size() + inputs.size());
    merged.insert(merged.end(), weights.begin(), weights.end());
    merged.insert(merged.end(), inputs.begin(), inputs.end());

    float sum = std::accumulate(merged.begin(), merged.end(), 0.0f);
    printf("Value: %f\n", sum);
    return 0;
}
