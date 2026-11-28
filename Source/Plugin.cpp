#include "FlueProcessor.h"
#include "FlueEditor.h"

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new FlueProcessor();
}
