import { useEffect, useState } from 'react';
import { useMutation, useQueryClient } from '@tanstack/react-query';
import {
  AutoComplete,
  Alert,
  Button,
  Form,
  Input,
  InputNumber,
  Radio,
  Select,
  Tabs,
  message,
} from 'antd';
import { useSearchParams } from 'react-router-dom';
import { api } from '../api';
import { ApiError } from '../api/client';
import { useBoot, useParents } from '../api/hooks';
import ImportWizard from '../features/parent-order/ImportWizard';
import AmendModal from '../features/parent-order/AmendModal';
import ParentDrawer from '../features/parent-order/ParentDrawer';
import ParentGrid from '../features/parent-order/ParentGrid';
import { allowedActions } from '../features/parent-order/stateMachine';
import { PARENT_ACTION_TEXT } from '../shared/constants';
import { describeError } from '../shared/errors';
import type {
  AmendParentRequest,
  CreateParentRequest,
  MarginType,
  ParentAction,
  ParentOrder,
  Side,
} from '../shared/types';
import { useSessionStore } from '../stores/session';

interface CreateFormValues {
  name: string;
  code: string;
  side: Side;
  marginType?: MarginType;
  targetQty: number;
  benchmark: 'TWAP' | 'POV' | 'VWAP' | 'SMART';
  startTime: string;
  endTime: string;
  priceLimit?: string;
}

const MARGIN_TYPE_OPTIONS: { value: MarginType; label: string }[] = [
  { value: 'collat_buy', label: '担保品买入' },
  { value: 'collat_sell', label: '担保品卖出' },
  { value: 'fin_buy', label: '融资买入' },
  { value: 'sec_sell', label: '融券卖出' },
  { value: 'buy_to_cover', label: '买券还券' },
  { value: 'direct_repay', label: '直接还款' },
];

const MARGIN_BUY_TYPES: ReadonlySet<MarginType> = new Set([
  'collat_buy',
  'fin_buy',
  'buy_to_cover',
]);

function CreateParentForm({ onCreated }: { onCreated(): void }) {
  const [form] = Form.useForm<CreateFormValues>();
  const queryClient = useQueryClient();
  const acctId = useSessionStore((state) => state.acctId);
  const bizType = useSessionStore((state) => state.bizType);
  const { data: boot } = useBoot();

  // The account selector is global. Clear direction fields whenever it changes so a
  // spot buy/sell value can never leak into a margin form (or vice versa).
  useEffect(() => {
    form.setFieldsValue({ side: 'buy', marginType: undefined });
    form.setFields([{ name: 'marginType', errors: [] }]);
  }, [bizType, form]);

  const create = useMutation({
    mutationFn: (input: CreateParentRequest) => api.createParent(input),
    onSuccess: () => {
      message.success('母单已创建');
      form.resetFields();
      void queryClient.invalidateQueries({ queryKey: ['parents'] });
      onCreated();
    },
    onError: (error) => {
      const described =
        error instanceof ApiError
          ? describeError(error.code, error.message)
          : { title: '系统异常', detail: '创建母单失败' };
      void message.error(`${described.title}：${described.detail}`);
    },
  });

  const onFinish = (values: CreateFormValues) => {
    if (!acctId || bizType === 'future') {
      return;
    }
    const side =
      bizType === 'margin'
        ? (MARGIN_BUY_TYPES.has(values.marginType as MarginType) ? 'buy' : 'sell')
        : values.side;
    create.mutate({
      name: values.name,
      acctId,
      bizType,
      code: values.code,
      side,
      marginType: bizType === 'margin' ? (values.marginType ?? null) : null,
      targetQty: values.targetQty,
      benchmark: values.benchmark,
      startTime: values.startTime,
      endTime: values.endTime,
      priceLimit: values.priceLimit ?? '',
    });
  };

  return (
    <Form<CreateFormValues>
      form={form}
      layout="vertical"
      className="algo-create"
      initialValues={{
        side: 'buy',
        benchmark: 'TWAP',
        startTime: '09:30',
        endTime: '14:57',
      }}
      onFinish={onFinish}
    >
      <div className="form-row">
        <Form.Item
          label="名称"
          name="name"
          rules={[{ required: true, message: '请输入名称' }]}
        >
          <Input placeholder="例如：茅台建仓-1120" />
        </Form.Item>
        <Form.Item
          label="代码"
          name="code"
          rules={[{ required: true, message: '请选择代码' }]}
        >
          <AutoComplete
            options={(boot?.codes ?? []).map((item) => ({
              value: item.code,
              label: `${item.code} ${item.name}`,
            }))}
            filterOption={(input, option) => String(option?.label ?? '').includes(input)}
            placeholder="代码 / 名称"
          />
        </Form.Item>
      </div>
      {bizType === 'spot' && (
        <Form.Item label="方向" name="side">
          <Radio.Group
            optionType="button"
            buttonStyle="solid"
            options={[
              { value: 'buy', label: '买入' },
              { value: 'sell', label: '卖出' },
            ]}
          />
        </Form.Item>
      )}
      {bizType === 'margin' && (
        <Form.Item
          label="两融方向"
          name="marginType"
          rules={[{ required: true, message: '请选择两融交易方向' }]}
        >
          <Select
            options={MARGIN_TYPE_OPTIONS}
            placeholder="请选择担保品、融资融券方向"
          />
        </Form.Item>
      )}
      {bizType === 'future' && (
        <Alert
          type="info"
          showIcon
          message="期货账号暂不支持算法拆单"
          description="请切换到现货或两融资金账号后创建拆单母单。"
        />
      )}
      <div className="form-row">
        <Form.Item
          label="目标数量"
          name="targetQty"
          rules={[{ required: true, message: '请输入目标数量' }]}
        >
          <InputNumber min={1} precision={0} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="成交基准" name="benchmark">
          <Select
            options={[
              { value: 'TWAP', label: 'TWAP 时间加权' },
              { value: 'POV', label: 'POV 参与率' },
              { value: 'VWAP', label: 'VWAP 成交量加权' },
              { value: 'SMART', label: '智能执行' },
            ]}
          />
        </Form.Item>
      </div>
      <div className="form-row">
        <Form.Item label="开始时间" name="startTime">
          <Input type="time" step={300} />
        </Form.Item>
        <Form.Item label="结束时间" name="endTime">
          <Input type="time" step={300} />
        </Form.Item>
      </div>
      <Form.Item label="价格上限" name="priceLimit">
        <Input placeholder="留空则不限" />
      </Form.Item>
      <Button
        type="primary"
        htmlType="submit"
        loading={create.isPending}
        disabled={bizType === 'future'}
      >
        提交
      </Button>
    </Form>
  );
}

export default function AlgoPage() {
  const [searchParams, setSearchParams] = useSearchParams();
  const queryClient = useQueryClient();
  const tab = searchParams.get('tab') === 'create' ? 'create' : 'list';
  const { data: parents = [] } = useParents();
  const bizType = useSessionStore((state) => state.bizType);
  const [detailId, setDetailId] = useState<string | null>(null);
  const [selectedIds, setSelectedIds] = useState<string[]>([]);
  const [amendParent, setAmendParent] = useState<ParentOrder | null>(null);
  const [importOpen, setImportOpen] = useState(false);
  const [batchBusy, setBatchBusy] = useState(false);

  const selectedParents = parents.filter((item) => selectedIds.includes(item.parentId));
  const batchActions: ParentAction[] = ['start', 'pause', 'resume', 'stop'];
  const commonBatchActions = batchActions.filter(
    (action) =>
      selectedParents.length > 0 &&
      selectedParents.every((parent) =>
        !parent.controlPending && allowedActions(parent.status).includes(action)),
  );
  const toolbarActions: ParentAction[] = [...batchActions, 'amend'];

  const actionMutation = useMutation({
    mutationFn: ({
      parentId,
      action,
      params,
    }: {
      parentId: string;
      action: ParentAction;
      params?: Record<string, unknown>;
    }) => api.parentAction(parentId, action, params),
    onSuccess: () => {
      void queryClient.invalidateQueries({ queryKey: ['parents'] });
      void queryClient.invalidateQueries({ queryKey: ['parent'] });
    },
    onError: (error) => {
      const described =
        error instanceof ApiError
          ? describeError(error.code, error.message)
          : { title: '系统异常', detail: '操作失败' };
      void message.error(`${described.title}：${described.detail}`);
    },
  });

  const openDetail = (parent: ParentOrder) => setDetailId(parent.parentId);

  const runBatchAction = async (action: ParentAction) => {
    const targets = selectedParents.filter((parent) =>
      !parent.controlPending && allowedActions(parent.status).includes(action),
    );
    if (targets.length === 0) {
      return;
    }
    setBatchBusy(true);
    const results = await Promise.allSettled(
      targets.map((parent) =>
        actionMutation.mutateAsync({ parentId: parent.parentId, action }),
      ),
    );
    setBatchBusy(false);
    const failed = results.filter((result) => result.status === 'rejected').length;
    if (failed > 0) {
      void message.warning(`${failed} 个母单操作失败，请刷新后重试`);
    }
  };

  const handleAction = (parentId: string, action: ParentAction) => {
    if (action === 'amend') {
      const target = parents.find((item) => item.parentId === parentId);
      if (target && !target.controlPending) {
        setAmendParent(target);
      }
      return;
    }
    const target = parents.find((item) => item.parentId === parentId);
    if (target?.controlPending) return;
    actionMutation.mutate({ parentId, action });
  };

  const submitAmend = (values: AmendParentRequest) => {
    if (!amendParent || amendParent.controlPending) {
      return;
    }
    actionMutation.mutate(
      { parentId: amendParent.parentId, action: 'amend', params: { ...values } },
      { onSuccess: () => setAmendParent(null) },
    );
  };

  return (
    <div className="page algo-page">
      <Tabs
        activeKey={tab}
        onChange={(key) => setSearchParams(key === 'list' ? {} : { tab: key })}
        items={[
          {
            key: 'list',
            label: '母单列表',
            children: (
              <>
                <div className="grid-toolbar" data-testid="algo-toolbar">
                  <div className="grid-toolbar-summary">
                    <span className="muted">
                      共 {parents.length} 个母单
                      {selectedParents.length > 0 ? ` · 已选 ${selectedParents.length} 个` : ''}
                    </span>
                    <span className="grid-toolbar-hint">点击蓝色母单名称查看详情</span>
                    <span className="grid-toolbar-hint">勾选后批量操作</span>
                  </div>
                  <div className="toolbar-actions">
                    {toolbarActions.map((action) => (
                      <Button
                        key={action}
                        disabled={
                          selectedParents.length === 0 ||
                          (action === 'amend'
                            ? selectedParents.length !== 1 ||
                              selectedParents[0].controlPending ||
                              !allowedActions(selectedParents[0].status).includes(action)
                            : !commonBatchActions.includes(action))
                        }
                        danger={action === 'stop'}
                        type={
                          action === 'start' || action === 'resume'
                            ? 'primary'
                            : 'default'
                        }
                        loading={batchBusy}
                        onClick={() => {
                          if (action === 'amend' && selectedParents.length === 1) {
                            setAmendParent(selectedParents[0]);
                          } else {
                            void runBatchAction(action);
                          }
                        }}
                      >
                        {selectedParents.length > 1 && action !== 'amend'
                          ? `批量${PARENT_ACTION_TEXT[action]}`
                          : PARENT_ACTION_TEXT[action]}
                      </Button>
                    ))}
                    <Button
                      onClick={() => setImportOpen(true)}
                      disabled={bizType === 'future'}
                      title={bizType === 'future' ? '期货账号暂不支持算法拆单' : undefined}
                    >
                      批量导入
                    </Button>
                  </div>
                </div>
                <ParentGrid
                  parents={parents}
                  onNameClick={openDetail}
                  onSelectionChanged={(rows) =>
                    setSelectedIds(rows.map((row) => row.parentId))
                  }
                />
              </>
            ),
          },
          {
            key: 'create',
            label: '创建母单',
            children: <CreateParentForm onCreated={() => setSearchParams({})} />,
          },
        ]}
      />

      <ParentDrawer
        parentId={detailId}
        busy={actionMutation.isPending || batchBusy}
        onClose={() => setDetailId(null)}
        onAction={handleAction}
      />

      <AmendModal
        parent={amendParent}
        busy={actionMutation.isPending}
        onCancel={() => setAmendParent(null)}
        onSubmit={submitAmend}
      />

      <ImportWizard
        open={importOpen}
        bizType={bizType}
        onClose={() => setImportOpen(false)}
        onImported={() => setSearchParams({})}
      />
    </div>
  );
}
