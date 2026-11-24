#include <cstdio>
#include <vector>
#include <numeric>

int main()
{
    std::vector<float> weights = {1.0f, 2.0f, 3.0f};
    std::vector<float> inputs = {0.5f, -0.2f, 0.8f};

    float bias = 0.1f;
    float sum = 0.1f;

    for (int i = 0; i < weights.size(); i += 1)
    {
        sum += weights[i] * inputs[i];
    }

    float z = sum + bias; // 편향치 합산

    printf("Value: %f\n", z);
    return 0;
}
