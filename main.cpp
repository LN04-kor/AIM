#include <cstdio>
#include <vector>
#include <numeric>

int main()
{
    std::vector<float> weights = {1.0, 2.0, 3.0};
    std::vector<float> inputs = {0.5, -0.2, 0.8};

    float sum = 0.0;

    for (int i = 0; i < weights.size(); i += 1)
    {
        sum += weights[i] * inputs[i];
    }

    printf("Value: %f\n", sum);
    return 0;
}
