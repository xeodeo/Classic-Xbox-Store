#include "store/SegmentSchedule.h"

SegmentSchedule::SegmentSchedule(long long count, int ahead) : m_states(static_cast<size_t>(count)), m_ahead(ahead) {}

SegmentSchedule::Millis SegmentSchedule::stallLimit() const
{
    if (!m_fetchTime) return kInitialStall;
    // Twice a normal fetch: slower than that is a straggler, not ordinary variation.
    const uint32_t limit = m_fetchTime->value * 2;
    return Millis{limit > kMinStall.value ? limit : kMinStall.value};
}

std::optional<SegmentSchedule::Work> SegmentSchedule::next(Tick now)
{
    const long long count = static_cast<long long>(m_states.size());
    if (m_consumed < count) {
        State& head = m_states[static_cast<size_t>(m_consumed)];
        // One extra copy at most: each copy holds a 1 MB buffer.
        if (head.firstIssue && !head.delivered && head.copies < 2 &&
            now.value - head.lastIssue.value >= stallLimit().value) {
            head.lastIssue = now;
            head.repeated = true;
            ++head.copies;
            return Work{Segment{m_consumed}, true};
        }
    }
    if (m_next < count && m_next - m_consumed < m_ahead) {
        State& s = m_states[static_cast<size_t>(m_next)];
        s.firstIssue = s.lastIssue = now;
        s.copies = 1;
        return Work{Segment{m_next++}, false};
    }
    return std::nullopt;
}

bool SegmentSchedule::deliver(Segment segment, Tick now)
{
    State& s = m_states[static_cast<size_t>(segment.index)];
    --s.copies;
    if (s.delivered) return false;
    s.delivered = true;
    ++m_delivered;
    // A repeated segment measures the stall, not a normal fetch.
    if (!s.repeated) {
        const uint32_t took = now.value - s.firstIssue->value;
        m_fetchTime = Millis{m_fetchTime ? (m_fetchTime->value * 3 + took) / 4 : took};
    }
    return true;
}

bool SegmentSchedule::fail(Segment segment)
{
    State& s = m_states[static_cast<size_t>(segment.index)];
    --s.copies;
    return !s.delivered && s.copies == 0;
}

bool SegmentSchedule::wanted(Segment segment) const
{
    return !m_states[static_cast<size_t>(segment.index)].delivered;
}

void SegmentSchedule::consumed(Segment segment)
{
    m_consumed = segment.index + 1;
}

bool SegmentSchedule::finished() const
{
    return m_delivered == static_cast<long long>(m_states.size());
}
