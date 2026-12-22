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

    auto charge(usize bytes) noexcept -> WebpResult<empty> {
        if (bytes > remaining_) return Err(Error::LimitExceeded());
        remaining_ -= bytes;
        return Ok(empty {});
    }

    auto reserve(usize bytes) noexcept -> WebpResult<WorkingReservation> {
        auto charged = charge(bytes);
        if (charged.is_err()) return Err(charged.unwrap_err());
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

class Vp8Rows {
    struct State;
    using Storage = Box<State, rstd::alloc::SharedAllocator>;
    Storage state_;
    explicit Vp8Rows(Storage state) noexcept;

public:
    Vp8Rows(Vp8Rows&&) noexcept;
    auto operator=(Vp8Rows&&) noexcept -> Vp8Rows&;
    ~Vp8Rows();
    static auto
         open(slice<u8> payload, Vp8Frame frame, WorkingBudget& budget, Option<usize> size = {})
             -> WebpResult<Vp8Rows>;
    void update(slice<u8> payload) noexcept;
    auto read_row(mut_ref<u8[]> rgba) -> WebpResult<empty>;
};

class Vp8lRows {
    struct State;
    using Storage = Box<State, rstd::alloc::SharedAllocator>;
    Storage state_;
    explicit Vp8lRows(Storage state) noexcept;

public:
    Vp8lRows(Vp8lRows&&) noexcept;
    auto operator=(Vp8lRows&&) noexcept -> Vp8lRows&;
    ~Vp8lRows();
    static auto open(slice<u8> payload, Header header, WorkingBudget& budget)
        -> WebpResult<Vp8lRows>;
    void update(slice<u8> payload) noexcept;
    auto read_row() -> WebpResult<slice<u32>>;
};

} // namespace liwebp
