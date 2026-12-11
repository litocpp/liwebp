module liwebp:native;
import liwebp;

using namespace rstd::prelude;

namespace liwebp
{
class WorkingBudget;

class WorkingReservation {
    Option<mut_ref<WorkingBudget>> budget_;
    usize                          bytes_ {};

    WorkingReservation(WorkingBudget& budget, usize bytes) noexcept
        : budget_(Some(mut_ref<WorkingBudget>::from_ref(budget))), bytes_(bytes) {}
    void release() noexcept;
    friend class WorkingBudget;

public:
    WorkingReservation() = default;
    WorkingReservation(WorkingReservation&& other) noexcept
        : budget_(other.budget_.take()), bytes_(other.bytes_) {}
    auto operator=(WorkingReservation&& other) noexcept -> WorkingReservation& {
        if (this != &other) {
            release();
            budget_ = other.budget_.take();
            bytes_  = other.bytes_;
        }
        return *this;
    }
    ~WorkingReservation() { release(); }
};

class WorkingBudget {
    usize                        remaining_;
    rstd::alloc::SharedAllocator allocator_;
    friend class WorkingReservation;

public:
    explicit WorkingBudget(usize limit, rstd::alloc::SharedAllocator allocator = {}) noexcept
        : remaining_(limit), allocator_(rstd::move(allocator)) {}
    auto allocator() const -> rstd::alloc::SharedAllocator { return allocator_.clone(); }
    WorkingBudget(const WorkingBudget&)                    = delete;
    auto operator=(const WorkingBudget&) -> WorkingBudget& = delete;

    auto reserve(usize bytes) noexcept -> WebpResult<WorkingReservation> {
        if (bytes > remaining_) return Err(Error::LimitExceeded());
        remaining_ -= bytes;
        return Ok(WorkingReservation(*this, bytes));
    }
};

inline void WorkingReservation::release() noexcept {
    if (budget_.is_some()) (*budget_)->remaining_ += bytes_;
}

template<typename T>
struct WorkingBuffer {
    WorkingReservation                                 reservation;
    ::alloc::vec::Vec<T, rstd::alloc::SharedAllocator> values;
};

template<typename T>
auto make_working_buffer(WorkingBudget& budget, usize count) -> WebpResult<WorkingBuffer<T>> {
    const auto bytes = count.checked_mul(usize(sizeof(T)));
    if (bytes.is_none()) return Err(Error::LimitExceeded());
    auto reserved = budget.reserve(*bytes);
    if (reserved.is_err()) return Err(reserved.unwrap_err());
    ::alloc::vec::Vec<T, rstd::alloc::SharedAllocator> values(budget.allocator());
    if (values.try_reserve_exact(count).is_err()) return Err(Error::Allocation());
    values.resize_with(count, [] {
        return T {};
    });
    return Ok(WorkingBuffer<T> { reserved.unwrap(), rstd::move(values) });
}

struct Vp8Frame {
    Header image;
    usize  first_partition_size;
};

auto decode_vp8(slice<u8>             payload,
                Vp8Frame              frame,
                licolor::PixelViewMut output,
                WorkingBudget&        budget) -> WebpResult<empty>;
auto decode_vp8l(slice<u8> image_stream, Header header, WorkingBudget& budget)
    -> WebpResult<WorkingBuffer<u32>>;
} // namespace liwebp
